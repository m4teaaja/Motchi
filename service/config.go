package service

import (
	"bufio"
	"errors"
	"fmt"
	"net/url"
	"os"
	"path/filepath"
	"strconv"
	"strings"
)

// Config contains the service's environment supplied settings. Secret values
// are deliberately not included in formatting or error messages.
type Config struct {
	DiscordClientID, DiscordClientSecret, DiscordBotToken      string
	DiscordGuildID, DiscordRoleCustomer, DiscordRoleBetaTester string
	DiscordRoleDeveloper, DiscordRoleAdmin                     string
	DiscordSupportChannelID, DiscordAuditChannelID             string
	DiscordRedirectURI, Environment, PublicURL                 string
	ProofIssuer, ProofAudience                                 string
	PostgresHost, PostgresDB, PostgresUser, PostgresPassword   string
	PostgresPort                                               int
	// V2QARepository acknowledges the non-durable in-memory V2 repository for
	// owned QA. It is honored only when Environment is "development".
	V2QARepository bool
}

func (Config) String() string     { return "service.Config{redacted}" }
func (c Config) GoString() string { return c.String() }

var requiredConfig = []string{
	"DISCORD_CLIENT_ID", "DISCORD_CLIENT_SECRET", "DISCORD_BOT_TOKEN", "DISCORD_GUILD_ID",
	"DISCORD_ROLE_CUSTOMER", "DISCORD_ROLE_BETA_TESTER", "DISCORD_ROLE_DEVELOPER", "DISCORD_ROLE_ADMIN",
	"DISCORD_REDIRECT_URI", "MOTCHI_ENV", "MOTCHI_PUBLIC_URL", "POSTGRES_HOST", "POSTGRES_PORT",
	"POSTGRES_DB", "POSTGRES_USER", "POSTGRES_PASSWORD",
}

// LoadConfig reads optional dotenv settings, then overlays the process
// environment. Missing values and malformed settings name variables only.
func LoadConfig() (Config, error) { return LoadConfigFrom(os.LookupEnv) }

func LoadConfigFrom(lookup func(string) (string, bool)) (Config, error) {
	if lookup == nil {
		return Config{}, errors.New("configuration unavailable")
	}
	values := map[string]string{}
	if path, ok := lookup("MOTCHI_ENV_FILE"); ok && path != "" {
		if err := readEnvFile(path, values); err != nil {
			return Config{}, err
		}
	}
	for key := range values {
		if value, ok := lookup(key); ok {
			values[key] = value
		}
	}
	for _, key := range requiredConfig {
		if v, ok := lookup(key); ok {
			values[key] = v
		}
		if strings.TrimSpace(values[key]) == "" {
			return Config{}, fmt.Errorf("missing required configuration %s", key)
		}
	}
	for _, key := range []string{"DISCORD_SUPPORT_CHANNEL_ID", "DISCORD_AUDIT_CHANNEL_ID", "MOTCHI_PROOF_ISSUER", "MOTCHI_PROOF_AUDIENCE", "MOTCHI_V2_QA_REPOSITORY"} {
		if v, ok := lookup(key); ok {
			values[key] = v
		}
	}
	port, err := strconv.Atoi(values["POSTGRES_PORT"])
	if err != nil || port < 1 || port > 65535 {
		return Config{}, errors.New("invalid configuration POSTGRES_PORT")
	}
	if !validPublicOrigin(values["MOTCHI_PUBLIC_URL"]) {
		return Config{}, errors.New("invalid configuration MOTCHI_PUBLIC_URL")
	}
	redirect := strings.TrimSuffix(values["MOTCHI_PUBLIC_URL"], "/") + "/v2/sessions/discord/callback"
	if values["DISCORD_REDIRECT_URI"] != redirect {
		return Config{}, errors.New("invalid configuration DISCORD_REDIRECT_URI")
	}
	issuer, audience := values["MOTCHI_PROOF_ISSUER"], values["MOTCHI_PROOF_AUDIENCE"]
	if (issuer != "" || audience != "") && (!proofIdentifier.MatchString(issuer) || !proofIdentifier.MatchString(audience)) {
		return Config{}, errors.New("invalid configuration MOTCHI_PROOF_ISSUER or MOTCHI_PROOF_AUDIENCE")
	}
	qaRepository, err := parseQAFlag(values["MOTCHI_V2_QA_REPOSITORY"])
	if err != nil {
		return Config{}, err
	}
	return Config{
		DiscordClientID: values["DISCORD_CLIENT_ID"], DiscordClientSecret: values["DISCORD_CLIENT_SECRET"],
		DiscordBotToken: values["DISCORD_BOT_TOKEN"], DiscordGuildID: values["DISCORD_GUILD_ID"],
		DiscordRoleCustomer: values["DISCORD_ROLE_CUSTOMER"], DiscordRoleBetaTester: values["DISCORD_ROLE_BETA_TESTER"],
		DiscordRoleDeveloper: values["DISCORD_ROLE_DEVELOPER"], DiscordRoleAdmin: values["DISCORD_ROLE_ADMIN"],
		DiscordSupportChannelID: values["DISCORD_SUPPORT_CHANNEL_ID"], DiscordAuditChannelID: values["DISCORD_AUDIT_CHANNEL_ID"],
		DiscordRedirectURI: redirect, Environment: values["MOTCHI_ENV"], PublicURL: values["MOTCHI_PUBLIC_URL"],
		ProofIssuer: issuer, ProofAudience: audience,
		PostgresHost: values["POSTGRES_HOST"], PostgresPort: port, PostgresDB: values["POSTGRES_DB"],
		PostgresUser: values["POSTGRES_USER"], PostgresPassword: values["POSTGRES_PASSWORD"],
		V2QARepository: qaRepository,
	}, nil
}

// parseQAFlag accepts only the explicit "1" acknowledgement, "0"/"" for the
// disabled default, and rejects every other value so a typo cannot silently
// disable the gate or enable QA mode accidentally.
func parseQAFlag(v string) (bool, error) {
	switch v {
	case "", "0":
		return false, nil
	case "1":
		return true, nil
	default:
		return false, errors.New("invalid configuration MOTCHI_V2_QA_REPOSITORY")
	}
}

func validPublicOrigin(raw string) bool {
	u, err := url.Parse(raw)
	if err != nil || raw != "https://"+u.Host || u.Hostname() == "" || u.User != nil || u.Host != strings.ToLower(u.Host) || strings.HasSuffix(u.Hostname(), ".") || u.Port() == "443" || strings.HasSuffix(u.Host, ":") {
		return false
	}
	if u.Port() != "" {
		port, err := strconv.Atoi(u.Port())
		if err != nil || port < 1 || port > 65535 || strconv.Itoa(port) != u.Port() {
			return false
		}
	}
	return true
}

func readEnvFile(path string, values map[string]string) error {
	abs, err := filepath.Abs(path)
	if err != nil {
		return errors.New("invalid configuration MOTCHI_ENV_FILE")
	}
	if resolved, resolveErr := filepath.EvalSymlinks(abs); resolveErr == nil {
		abs = resolved
	}
	// Dotenv files are intentionally kept outside this checkout so a repository
	// copy cannot accidentally become an operational secret source.
	wd, err := os.Getwd()
	if err != nil {
		return errors.New("invalid configuration MOTCHI_ENV_FILE")
	}
	root := repositoryBoundary(wd)
	rel, err := filepath.Rel(root, abs)
	if err != nil || rel == "." || (!filepath.IsAbs(rel) && rel != ".." && !strings.HasPrefix(rel, ".."+string(filepath.Separator))) {
		return errors.New("MOTCHI_ENV_FILE must be outside the repository")
	}
	f, err := os.Open(abs)
	if err != nil {
		return errors.New("cannot read configuration MOTCHI_ENV_FILE")
	}
	defer f.Close()
	s := bufio.NewScanner(f)
	s.Buffer(make([]byte, 1024), 16*1024)
	line := 0
	for s.Scan() {
		line++
		text := strings.TrimSpace(s.Text())
		if text == "" || strings.HasPrefix(text, "#") {
			continue
		}
		key, value, ok := strings.Cut(text, "=")
		key, value = strings.TrimSpace(key), strings.TrimSpace(value)
		if !ok || !validEnvName(key) || strings.ContainsAny(value, "\r\n\x00") {
			return fmt.Errorf("invalid dotenv syntax in MOTCHI_ENV_FILE at line %d", line)
		}
		if len(value) >= 2 && ((value[0] == '\'' && value[len(value)-1] == '\'') || (value[0] == '"' && value[len(value)-1] == '"')) {
			value = value[1 : len(value)-1]
		}
		if _, duplicate := values[key]; duplicate {
			return fmt.Errorf("duplicate dotenv variable %s", key)
		}
		values[key] = value
	}
	if err := s.Err(); err != nil {
		return errors.New("cannot read configuration MOTCHI_ENV_FILE")
	}
	return nil
}

func repositoryBoundary(dir string) string {
	for current := dir; ; current = filepath.Dir(current) {
		if _, err := os.Stat(filepath.Join(current, ".git")); err == nil {
			return current
		}
		parent := filepath.Dir(current)
		if parent == current {
			return dir
		}
	}
}

func validEnvName(s string) bool {
	if s == "" {
		return false
	}
	for i, c := range s {
		if !(c == '_' || c >= 'A' && c <= 'Z' || c >= 'a' && c <= 'z' || i > 0 && c >= '0' && c <= '9') {
			return false
		}
	}
	return true
}
