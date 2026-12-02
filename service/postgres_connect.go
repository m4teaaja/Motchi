package service

import (
	"context"
	"crypto/sha256"
	"database/sql"
	"encoding/hex"
	"errors"
	"fmt"
	"net"
	"net/url"
	"os"
	"path/filepath"
	"regexp"
	"runtime"
	"strconv"
	"strings"
	"time"

	_ "github.com/jackc/pgx/v5/stdlib"
)

var regexpIdentifier = regexp.MustCompile(`^[A-Za-z0-9._-]{1,63}$`)

// PostgresEndpoint is a TLS-verified PostgreSQL connection. String methods
// intentionally omit user, password, database, host, and certificate paths.
type PostgresEndpoint struct {
	Host, Database, User, Password, TLSRootCA string
	Port                                      int
}

func (PostgresEndpoint) String() string   { return "service.PostgresEndpoint{redacted}" }
func (PostgresEndpoint) GoString() string { return "service.PostgresEndpoint{redacted}" }

// DurableConfig contains runtime-only settings read from environment or an
// external dotenv file. Its formatting never includes secret or path values.
type DurableConfig struct {
	Config
	Primary, Checkpoint        PostgresEndpoint
	AuditJournalPath, SpoolDir string
	ReleaseInventoryDir        string
	ReleaseIndexSHA256         string
	PublicBind, InternalBind   string
	TLSCertificate, TLSKey     string
	IngressClientCAFile        string
	IngressClientCertSHA256    [32]byte
	V2BindingKey               []byte
}

func (DurableConfig) String() string   { return "service.DurableConfig{redacted}" }
func (DurableConfig) GoString() string { return "service.DurableConfig{redacted}" }

// LoadDurableConfigFrom extends the provider configuration with the two
// separately trusted database connections and external QA state paths.
func LoadDurableConfigFrom(lookup func(string) (string, bool)) (DurableConfig, error) {
	base, err := LoadConfigFrom(lookup)
	if err != nil {
		return DurableConfig{}, err
	}
	values, err := loadRawConfigValues(lookup)
	if err != nil {
		return DurableConfig{}, err
	}
	primary := PostgresEndpoint{Host: base.PostgresHost, Port: base.PostgresPort, Database: base.PostgresDB,
		User: base.PostgresUser, Password: base.PostgresPassword, TLSRootCA: strings.TrimSpace(values["POSTGRES_TLS_ROOT_CA"])}
	checkpointPort, err := requiredPort(values, "CHECKPOINT_POSTGRES_PORT")
	if err != nil {
		return DurableConfig{}, err
	}
	checkpoint := PostgresEndpoint{Host: strings.TrimSpace(values["CHECKPOINT_POSTGRES_HOST"]), Port: checkpointPort,
		Database: strings.TrimSpace(values["CHECKPOINT_POSTGRES_DB"]), User: strings.TrimSpace(values["CHECKPOINT_POSTGRES_USER"]),
		Password: values["CHECKPOINT_POSTGRES_PASSWORD"], TLSRootCA: strings.TrimSpace(values["CHECKPOINT_POSTGRES_TLS_ROOT_CA"])}
	for key, value := range map[string]string{
		"CHECKPOINT_POSTGRES_HOST": checkpoint.Host, "CHECKPOINT_POSTGRES_DB": checkpoint.Database,
		"CHECKPOINT_POSTGRES_USER": checkpoint.User, "CHECKPOINT_POSTGRES_PASSWORD": checkpoint.Password,
		"CHECKPOINT_POSTGRES_TLS_ROOT_CA": checkpoint.TLSRootCA,
		"POSTGRES_TLS_ROOT_CA":            primary.TLSRootCA,
	} {
		if strings.TrimSpace(value) == "" {
			return DurableConfig{}, fmt.Errorf("missing required configuration %s", key)
		}
	}
	if samePostgresEngine(primary, checkpoint) {
		return DurableConfig{}, errors.New("primary and checkpoint PostgreSQL engines must be separate")
	}
	for key, endpoint := range map[string]PostgresEndpoint{"POSTGRES_TLS_ROOT_CA": primary, "CHECKPOINT_POSTGRES_TLS_ROOT_CA": checkpoint} {
		if err := validateExternalRegularFile(endpoint.TLSRootCA, 1<<20, false); err != nil {
			return DurableConfig{}, fmt.Errorf("invalid configuration %s", key)
		}
	}
	publicBind := strings.TrimSpace(values["MOTCHI_BIND_PUBLIC"])
	internalBind := strings.TrimSpace(values["MOTCHI_BIND_INTERNAL"])
	if !loopbackAddress(publicBind) || !loopbackAddress(internalBind) || publicBind == internalBind {
		return DurableConfig{}, errors.New("invalid loopback listener configuration MOTCHI_BIND_PUBLIC or MOTCHI_BIND_INTERNAL")
	}
	journal := strings.TrimSpace(values["MOTCHI_AUDIT_JOURNAL"])
	spool := strings.TrimSpace(values["MOTCHI_SPOOL_DIR"])
	releaseDir := strings.TrimSpace(values["MOTCHI_RELEASE_INVENTORY_DIR"])
	if err := validateExternalRegularFile(journal, 1<<30, true); err != nil || validateExternalRegularFile(journal+denialJournalHeadSuffix, 4096, true) != nil {
		return DurableConfig{}, errors.New("invalid configuration MOTCHI_AUDIT_JOURNAL")
	}
	if err := validateExternalDirectory(spool, true); err != nil {
		return DurableConfig{}, errors.New("invalid configuration MOTCHI_SPOOL_DIR")
	}
	if err := validateExternalDirectory(releaseDir, false); err != nil {
		return DurableConfig{}, errors.New("invalid configuration MOTCHI_RELEASE_INVENTORY_DIR")
	}
	indexHash := strings.TrimSpace(values["MOTCHI_RELEASE_INDEX_SHA256"])
	if len(indexHash) != 64 || !lowerHex(indexHash) {
		return DurableConfig{}, errors.New("invalid configuration MOTCHI_RELEASE_INDEX_SHA256")
	}
	var bindingKey []byte
	bindingKey, err = hex.DecodeString(strings.TrimSpace(values["MOTCHI_V2_BINDING_KEY"]))
	if err != nil || len(bindingKey) != 32 {
		return DurableConfig{}, errors.New("invalid configuration MOTCHI_V2_BINDING_KEY")
	}
	certificate := strings.TrimSpace(values["MOTCHI_TLS_CERT_FILE"])
	keyPath := strings.TrimSpace(values["MOTCHI_TLS_KEY_FILE"])
	if err := validateExternalRegularFile(certificate, 1<<20, false); err != nil {
		return DurableConfig{}, errors.New("invalid configuration MOTCHI_TLS_CERT_FILE")
	}
	if err := validateExternalRegularFile(keyPath, 1<<20, false); err != nil {
		return DurableConfig{}, errors.New("invalid configuration MOTCHI_TLS_KEY_FILE")
	}
	if runtime.GOOS != "windows" {
		info, err := os.Stat(keyPath)
		if err != nil || info.Mode().Perm()&0o077 != 0 {
			return DurableConfig{}, errors.New("MOTCHI_TLS_KEY_FILE permissions must be owner-only")
		}
	}
	ingressCA := strings.TrimSpace(values["MOTCHI_INGRESS_CLIENT_CA_FILE"])
	ingressCertHash := strings.TrimSpace(values["MOTCHI_INGRESS_CLIENT_CERT_SHA256"])
	var ingressCertSHA256 [32]byte
	if (ingressCA == "") != (ingressCertHash == "") {
		return DurableConfig{}, errors.New("invalid authenticated ingress configuration")
	}
	if ingressCA != "" {
		if err := validateExternalRegularFile(ingressCA, 1<<20, false); err != nil || len(ingressCertHash) != 64 || !lowerHex(ingressCertHash) {
			return DurableConfig{}, errors.New("invalid authenticated ingress configuration")
		}
		decoded, err := hex.DecodeString(ingressCertHash)
		if err != nil || len(decoded) != len(ingressCertSHA256) {
			return DurableConfig{}, errors.New("invalid authenticated ingress configuration")
		}
		copy(ingressCertSHA256[:], decoded)
	}
	return DurableConfig{Config: base, Primary: primary, Checkpoint: checkpoint, AuditJournalPath: journal, SpoolDir: spool,
		ReleaseInventoryDir: releaseDir, ReleaseIndexSHA256: indexHash, PublicBind: publicBind, InternalBind: internalBind,
		TLSCertificate: certificate, TLSKey: keyPath, IngressClientCAFile: ingressCA,
		IngressClientCertSHA256: ingressCertSHA256, V2BindingKey: bindingKey}, nil
}

func samePostgresEngine(left, right PostgresEndpoint) bool {
	return left.Port == right.Port && normalizePostgresHost(left.Host) == normalizePostgresHost(right.Host)
}

func normalizePostgresHost(host string) string {
	host = strings.TrimSuffix(strings.TrimSpace(host), ".")
	if address := net.ParseIP(host); address != nil {
		if v4 := address.To4(); v4 != nil {
			return v4.String()
		}
		return address.String()
	}
	return strings.ToLower(host)
}

func LoadDurableConfig() (DurableConfig, error) { return LoadDurableConfigFrom(os.LookupEnv) }

func loadRawConfigValues(lookup func(string) (string, bool)) (map[string]string, error) {
	values := make(map[string]string)
	if path, ok := lookup("MOTCHI_ENV_FILE"); ok && path != "" {
		if err := readEnvFile(path, values); err != nil {
			return nil, err
		}
	}
	for key := range values {
		if value, ok := lookup(key); ok {
			values[key] = value
		}
	}
	for _, key := range []string{
		"CHECKPOINT_POSTGRES_HOST", "CHECKPOINT_POSTGRES_PORT", "CHECKPOINT_POSTGRES_DB", "CHECKPOINT_POSTGRES_USER", "CHECKPOINT_POSTGRES_PASSWORD", "CHECKPOINT_POSTGRES_TLS_ROOT_CA",
		"POSTGRES_TLS_ROOT_CA", "MOTCHI_AUDIT_JOURNAL", "MOTCHI_SPOOL_DIR", "MOTCHI_RELEASE_INVENTORY_DIR", "MOTCHI_RELEASE_INDEX_SHA256",
		"MOTCHI_BIND_PUBLIC", "MOTCHI_BIND_INTERNAL", "MOTCHI_TLS_CERT_FILE", "MOTCHI_TLS_KEY_FILE", "MOTCHI_V2_BINDING_KEY",
	} {
		if value, ok := lookup(key); ok {
			values[key] = value
		}
		if strings.TrimSpace(values[key]) == "" {
			return nil, fmt.Errorf("missing required configuration %s", key)
		}
	}
	for _, key := range []string{"MOTCHI_INGRESS_CLIENT_CA_FILE", "MOTCHI_INGRESS_CLIENT_CERT_SHA256"} {
		if value, ok := lookup(key); ok {
			values[key] = value
		}
	}
	return values, nil
}

func requiredPort(values map[string]string, key string) (int, error) {
	port, err := strconv.Atoi(strings.TrimSpace(values[key]))
	if err != nil || port < 1 || port > 65535 {
		return 0, fmt.Errorf("invalid configuration %s", key)
	}
	return port, nil
}

func loopbackAddress(value string) bool {
	host, port, err := net.SplitHostPort(value)
	if err != nil {
		return false
	}
	n, err := strconv.Atoi(port)
	if err != nil || n < 1 || n > 65535 {
		return false
	}
	if host == "localhost" {
		return true
	}
	ip := net.ParseIP(host)
	return ip != nil && ip.IsLoopback()
}

func validateExternalRegularFile(path string, maxSize int64, writable bool) error {
	if !filepath.IsAbs(path) {
		return ErrInvalid
	}
	info, err := os.Lstat(path)
	if err != nil || !info.Mode().IsRegular() || info.Size() < 0 || info.Size() > maxSize {
		return ErrInvalid
	}
	if resolved, err := filepath.EvalSymlinks(path); err != nil || !samePath(path, resolved) {
		return ErrInvalid
	}
	root := repositoryBoundary(mustWorkingDirectory())
	rel, err := filepath.Rel(root, path)
	if err != nil || rel == "." || !filepath.IsAbs(rel) && rel != ".." && !strings.HasPrefix(rel, ".."+string(filepath.Separator)) {
		return ErrInvalid
	}
	if !writable && info.Mode().Perm()&0o022 != 0 && runtime.GOOS != "windows" {
		return ErrInvalid
	}
	return nil
}

func validateExternalDirectory(path string, private bool) error {
	if !filepath.IsAbs(path) {
		return ErrInvalid
	}
	info, err := os.Lstat(path)
	if err != nil || !info.IsDir() || info.Mode()&os.ModeSymlink != 0 {
		return ErrInvalid
	}
	root := repositoryBoundary(mustWorkingDirectory())
	rel, err := filepath.Rel(root, path)
	if err != nil || rel == "." || !filepath.IsAbs(rel) && rel != ".." && !strings.HasPrefix(rel, ".."+string(filepath.Separator)) {
		return ErrInvalid
	}
	if runtime.GOOS != "windows" {
		if private && info.Mode().Perm()&0o077 != 0 || !private && info.Mode().Perm()&0o022 != 0 {
			return ErrInvalid
		}
	}
	return nil
}

func samePath(left, right string) bool {
	left, _ = filepath.Abs(left)
	right, _ = filepath.Abs(right)
	return strings.EqualFold(filepath.Clean(left), filepath.Clean(right))
}

func mustWorkingDirectory() string {
	wd, err := os.Getwd()
	if err != nil {
		return string(filepath.Separator)
	}
	return wd
}

// OpenPostgresDatabase enforces TLS hostname verification, bounded pool sizes,
// connection deadlines, and a short readiness probe. It returns no driver
// errors that might contain connection text or configuration values.
func OpenPostgresDatabase(ctx context.Context, endpoint PostgresEndpoint, application string) (*sql.DB, error) {
	if err := validatePostgresEndpoint(endpoint); err != nil || !regexpIdentifier.MatchString(application) {
		return nil, ErrInvalid
	}
	values := url.Values{}
	values.Set("sslmode", "verify-full")
	values.Set("sslrootcert", endpoint.TLSRootCA)
	values.Set("connect_timeout", "3")
	values.Set("application_name", application)
	u := url.URL{Scheme: "postgres", Host: net.JoinHostPort(endpoint.Host, strconv.Itoa(endpoint.Port)),
		User: url.UserPassword(endpoint.User, endpoint.Password), Path: "/" + endpoint.Database, RawQuery: values.Encode()}
	db, err := sql.Open("pgx", u.String())
	if err != nil {
		return nil, ErrUnavailable
	}
	db.SetMaxOpenConns(16)
	db.SetMaxIdleConns(8)
	db.SetConnMaxLifetime(30 * time.Minute)
	db.SetConnMaxIdleTime(5 * time.Minute)
	probe, cancel := context.WithTimeout(ctx, 5*time.Second)
	defer cancel()
	if err := db.PingContext(probe); err != nil {
		_ = db.Close()
		return nil, ErrUnavailable
	}
	return db, nil
}

func validatePostgresEndpoint(endpoint PostgresEndpoint) error {
	if endpoint.Host == "" || endpoint.Database == "" || endpoint.User == "" || endpoint.Password == "" || endpoint.Port < 1 || endpoint.Port > 65535 {
		return ErrInvalid
	}
	if strings.ContainsAny(endpoint.Host, "\x00/\\") || strings.ContainsAny(endpoint.Database, "\x00/\\") ||
		strings.ContainsAny(endpoint.User, "\x00\r\n") || strings.ContainsAny(endpoint.Password, "\x00\r\n") {
		return ErrInvalid
	}
	if endpoint.TLSRootCA == "" {
		return ErrInvalid
	}
	return nil
}

// HashReleaseIndex returns the SHA-256 expected by the immutable QA pin.
func HashReleaseIndex(raw []byte) string {
	digest := sha256.Sum256(raw)
	return hex.EncodeToString(digest[:])
}
