package main

import (
	"bytes"
	"context"
	"crypto/tls"
	"crypto/x509"
	"encoding/json"
	"encoding/pem"
	"errors"
	"fmt"
	"io"
	"log"
	"net"
	"net/http"
	"net/url"
	"os"
	"os/signal"
	"path/filepath"
	"runtime"
	"strings"
	"syscall"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

const (
	startupBudget  = 20 * time.Second
	shutdownBudget = 30 * time.Second
)

func main() {
	if err := run(os.Args[1:]); err != nil {
		fmt.Fprintln(os.Stderr, "motchi service stopped:", err)
		os.Exit(1)
	}
}

func run(args []string) error {
	if len(args) == 2 && args[0] == "init-journal" {
		return initJournal(args[1])
	}
	if len(args) != 1 {
		return errors.New("usage: svc serve | migrate-primary | migrate-checkpoint | init-journal <path>")
	}
	switch args[0] {
	case "serve":
		return serve()
	case "migrate-primary":
		return migratePrimary()
	case "migrate-checkpoint":
		return migrateCheckpoint()
	default:
		return errors.New("unknown command")
	}
}

func migratePrimary() error {
	config, err := svc.LoadDurableConfig()
	if err != nil {
		return err
	}
	ctx, cancel := context.WithTimeout(context.Background(), startupBudget)
	defer cancel()
	db, err := svc.OpenPostgresDatabase(ctx, config.Primary, "motchi-s07-migrate-primary")
	if err != nil {
		return errors.New("primary database unavailable")
	}
	defer db.Close()
	if err := (&svc.PostgresStore{DB: db}).Migrate(ctx); err != nil {
		return errors.New("primary schema migration failed")
	}
	return nil
}

func migrateCheckpoint() error {
	config, err := svc.LoadDurableConfig()
	if err != nil {
		return err
	}
	ctx, cancel := context.WithTimeout(context.Background(), startupBudget)
	defer cancel()
	db, err := svc.OpenPostgresDatabase(ctx, config.Checkpoint, "motchi-s07-migrate-checkpoint")
	if err != nil {
		return errors.New("checkpoint database unavailable")
	}
	defer db.Close()
	checkpoint, err := svc.NewPostgresCheckpointStore(db)
	if err != nil || checkpoint.Migrate(ctx) != nil {
		return errors.New("checkpoint schema migration failed")
	}
	return nil
}

func serve() error {
	config, err := svc.LoadDurableConfig()
	if err != nil {
		return err
	}
	if config.Environment != "development" && config.Environment != "test" {
		return errors.New("this executable accepts only local QA environments")
	}
	if config.IngressClientCAFile == "" || config.IngressClientCertSHA256 == ([32]byte{}) {
		return errors.New("authenticated loopback ingress is required")
	}
	proxyClientCAs, err := loadProxyClientCAs(config.IngressClientCAFile)
	if err != nil {
		return errors.New("authenticated ingress CA is invalid")
	}
	inputs, host, root, err := svc.LoadPinnedReleaseInventory(config.ReleaseInventoryDir, config.ReleaseIndexSHA256, config.Environment)
	if err != nil {
		return errors.New("pinned release inventory rejected")
	}

	ctx, cancel := context.WithTimeout(context.Background(), startupBudget)
	defer cancel()
	primaryDB, err := svc.OpenPostgresDatabase(ctx, config.Primary, "motchi-s07-primary")
	if err != nil {
		return errors.New("primary database unavailable")
	}
	checkpointDB, err := svc.OpenPostgresDatabase(ctx, config.Checkpoint, "motchi-s07-checkpoint")
	if err != nil {
		_ = primaryDB.Close()
		return errors.New("checkpoint database unavailable")
	}
	closeDatabases := func() {
		_ = checkpointDB.Close()
		_ = primaryDB.Close()
	}
	checkpoint, err := svc.NewPostgresCheckpointStore(checkpointDB)
	if err != nil {
		closeDatabases()
		return errors.New("checkpoint adapter unavailable")
	}
	journal, err := svc.OpenDenialJournal(config.AuditJournalPath, 65536, checkpoint)
	if err != nil {
		closeDatabases()
		return errors.New("denial journal unavailable")
	}
	store, err := svc.NewPostgresV2Store(primaryDB, checkpoint, journal)
	if err != nil {
		_ = journal.Close()
		closeDatabases()
		return errors.New("durable repository unavailable")
	}
	if err = store.RequireInventoryPin(config.ReleaseIndexSHA256); err == nil {
		err = store.Initialize(ctx)
	}
	if err != nil {
		closeInitialized(store, checkpointDB, primaryDB)
		return errors.New("durable state reconciliation failed")
	}

	anchor := time.Now()
	inventory, err := svc.NewSignedInventory(host, root, func() time.Time { return time.Now().UTC() }, store)
	if err == nil {
		err = inventory.Activate(ctx, inputs)
	}
	if err == nil {
		err = store.AcceptInventoryPin(ctx)
	}
	if err != nil {
		closeInitialized(store, checkpointDB, primaryDB)
		return errors.New("pinned inventory activation failed")
	}
	repository := store.V2Repository()
	if repository == nil {
		closeInitialized(store, checkpointDB, primaryDB)
		return errors.New("durable repository seal unavailable")
	}
	discord, err := svc.NewDiscordV2(config.Config, repository, nil, nil, func() (time.Time, time.Duration) {
		now := time.Now()
		return now.UTC(), now.Sub(anchor)
	})
	if err != nil {
		closeInitialized(store, checkpointDB, primaryDB)
		return errors.New("Discord V2 provider composition failed")
	}

	publicServer := (&svc.Server{
		DiscordV2: discord,
		Inventory: inventory,
		Config: svc.ServerConfig{
			ListenerMode:          svc.PublicListenerV2,
			V2BindingKey:          config.V2BindingKey,
			Readiness:             store,
			SpoolDirectory:        config.SpoolDir,
			RequestTimeout:        15 * time.Second,
			RequireProxySource:    true,
			ProxyClientCertSHA256: config.IngressClientCertSHA256,
		},
	}).HTTPServer(config.PublicBind)
	publicServer.ErrorLog = discardLogger()
	internalServer := (&svc.Server{Config: svc.ServerConfig{Readiness: store}}).InternalHTTPServer(config.InternalBind)
	internalServer.ErrorLog = discardLogger()
	clear(config.V2BindingKey)

	certificate, err := loadOriginCertificate(config.TLSCertificate, config.TLSKey, config.PublicURL)
	if err != nil {
		closeInitialized(store, checkpointDB, primaryDB)
		return errors.New("origin certificate is invalid")
	}
	publicListener, err := net.Listen("tcp", config.PublicBind)
	if err != nil || !listenerIsLoopback(publicListener) {
		if publicListener != nil {
			_ = publicListener.Close()
		}
		closeInitialized(store, checkpointDB, primaryDB)
		return errors.New("public listener must bind to loopback")
	}
	internalListener, err := net.Listen("tcp", config.InternalBind)
	if err != nil || !listenerIsLoopback(internalListener) {
		_ = publicListener.Close()
		if internalListener != nil {
			_ = internalListener.Close()
		}
		closeInitialized(store, checkpointDB, primaryDB)
		return errors.New("internal listener must bind to loopback")
	}
	publicTLS := tls.NewListener(publicListener, &tls.Config{
		MinVersion: tls.VersionTLS12, Certificates: []tls.Certificate{certificate}, NextProtos: []string{"http/1.1"},
		ClientAuth: tls.RequireAndVerifyClientCert, ClientCAs: proxyClientCAs,
		VerifyConnection: func(state tls.ConnectionState) error {
			return svc.VerifyIngressProxyClient(state, config.IngressClientCertSHA256)
		},
	})

	serveErrors := make(chan error, 2)
	go func() { serveErrors <- publicServer.Serve(publicTLS) }()
	go func() { serveErrors <- internalServer.Serve(internalListener) }()
	signalContext, stopSignals := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stopSignals()
	var serveErr error
	select {
	case <-signalContext.Done():
	case serveErr = <-serveErrors:
		if errors.Is(serveErr, http.ErrServerClosed) {
			serveErr = nil
		}
	}

	shutdown, stopShutdown := context.WithTimeout(context.Background(), shutdownBudget)
	defer stopShutdown()
	results := make(chan error, 2)
	go func() { results <- publicServer.Shutdown(shutdown) }()
	go func() { results <- internalServer.Shutdown(shutdown) }()
	shutdownErr := <-results
	if other := <-results; shutdownErr == nil {
		shutdownErr = other
	}
	if shutdownErr != nil {
		_ = publicServer.Close()
		_ = internalServer.Close()
		return errors.New("HTTP shutdown exceeded its bound; durable stores left for process exit recovery")
	}
	closeCtx, closeCancel := context.WithTimeout(context.Background(), shutdownBudget)
	defer closeCancel()
	if err := discord.Close(closeCtx); err != nil {
		return errors.New("Discord claim cleanup failed; restart reconciliation required")
	}
	if err := store.Close(closeCtx); err != nil {
		return errors.New("durable journal close failed; restart reconciliation required")
	}
	closeDatabases()
	if serveErr != nil {
		return errors.New("HTTP listener stopped unexpectedly")
	}
	return nil
}

func loadProxyClientCAs(path string) (*x509.CertPool, error) {
	file, err := os.Open(path)
	if err != nil {
		return nil, errors.New("client CA read failed")
	}
	defer file.Close()
	encoded, err := io.ReadAll(io.LimitReader(file, (1<<20)+1))
	if err != nil || len(encoded) > 1<<20 {
		return nil, errors.New("client CA size rejected")
	}
	pool := x509.NewCertPool()
	count := 0
	for len(bytes.TrimSpace(encoded)) != 0 {
		encoded = bytes.TrimSpace(encoded)
		if !bytes.HasPrefix(encoded, []byte("-----BEGIN CERTIFICATE-----")) {
			return nil, errors.New("client CA encoding rejected")
		}
		block, rest := pem.Decode(encoded)
		if block == nil || block.Type != "CERTIFICATE" || len(block.Headers) != 0 {
			return nil, errors.New("client CA encoding rejected")
		}
		cert, err := x509.ParseCertificate(block.Bytes)
		if err != nil || !cert.IsCA || !cert.BasicConstraintsValid || cert.KeyUsage&x509.KeyUsageCertSign == 0 {
			return nil, errors.New("client CA certificate rejected")
		}
		pool.AddCert(cert)
		count++
		encoded = rest
	}
	if count == 0 {
		return nil, errors.New("client CA unavailable")
	}
	return pool, nil
}

func closeInitialized(store *svc.PostgresV2Store, checkpointDB, primaryDB interface{ Close() error }) {
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	if store != nil {
		_ = store.Close(ctx)
	}
	if checkpointDB != nil {
		_ = checkpointDB.Close()
	}
	if primaryDB != nil {
		_ = primaryDB.Close()
	}
}

func loadOriginCertificate(certPath, keyPath, origin string) (tls.Certificate, error) {
	pair, err := tls.LoadX509KeyPair(certPath, keyPath)
	if err != nil || len(pair.Certificate) == 0 {
		return tls.Certificate{}, errors.New("certificate load failed")
	}
	leaf, err := x509.ParseCertificate(pair.Certificate[0])
	parsedOrigin, originErr := url.Parse(origin)
	if err != nil || originErr != nil || parsedOrigin.Hostname() == "" ||
		leaf.VerifyHostname(parsedOrigin.Hostname()) != nil || time.Now().Before(leaf.NotBefore) || !time.Now().Before(leaf.NotAfter) {
		return tls.Certificate{}, errors.New("certificate identity or validity failed")
	}
	pair.Leaf = leaf
	return pair, nil
}

func listenerIsLoopback(listener net.Listener) bool {
	if listener == nil {
		return false
	}
	address, ok := listener.Addr().(*net.TCPAddr)
	return ok && address.IP != nil && address.IP.IsLoopback()
}

func discardLogger() *log.Logger { return log.New(io.Discard, "", 0) }

func initJournal(path string) error {
	if !filepath.IsAbs(path) {
		return errors.New("journal path must be absolute")
	}
	path = filepath.Clean(path)
	parent := filepath.Dir(path)
	info, err := os.Lstat(parent)
	resolved, resolveErr := filepath.EvalSymlinks(parent)
	if err != nil || resolveErr != nil || !info.IsDir() || info.Mode()&os.ModeSymlink != 0 || !samePath(parent, resolved) || !outsideCheckout(path) {
		return errors.New("journal directory must be a real external directory")
	}
	if runtime.GOOS != "windows" && info.Mode().Perm()&0o077 != 0 {
		return errors.New("journal directory must be owner-only")
	}
	headPath := path + ".head"
	journal, err := os.OpenFile(path, os.O_CREATE|os.O_EXCL|os.O_RDWR, 0o600)
	if err != nil {
		return errors.New("journal already exists or could not be created")
	}
	if err := journal.Sync(); err != nil {
		_ = journal.Close()
		_ = os.Remove(path)
		return errors.New("journal initialization failed")
	}
	if err := journal.Close(); err != nil {
		_ = os.Remove(path)
		return errors.New("journal initialization failed")
	}
	head, err := os.OpenFile(headPath, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0o600)
	if err != nil {
		_ = os.Remove(path)
		return errors.New("journal head already exists or could not be created")
	}
	data, _ := json.Marshal(struct {
		Generation uint64 `json:"g"`
		Sequence   uint64 `json:"s"`
		EventID    uint64 `json:"e"`
		Digest     string `json:"d"`
	}{Digest: strings.Repeat("0", 64)})
	if _, err = head.Write(data); err == nil {
		err = head.Sync()
	}
	if closeErr := head.Close(); err == nil {
		err = closeErr
	}
	if err != nil {
		_ = os.Remove(headPath)
		_ = os.Remove(path)
		return errors.New("journal head initialization failed")
	}
	if runtime.GOOS != "windows" {
		directory, openErr := os.Open(parent)
		if openErr == nil {
			_ = directory.Sync()
			_ = directory.Close()
		}
	}
	return nil
}

func outsideCheckout(path string) bool {
	current, err := os.Getwd()
	if err != nil {
		return false
	}
	for {
		if _, err := os.Stat(filepath.Join(current, ".git")); err == nil {
			rel, err := filepath.Rel(current, path)
			return err == nil && rel != "." && (rel == ".." || strings.HasPrefix(rel, ".."+string(filepath.Separator)))
		}
		parent := filepath.Dir(current)
		if parent == current {
			return true
		}
		current = parent
	}
}

func samePath(left, right string) bool {
	left, _ = filepath.Abs(left)
	right, _ = filepath.Abs(right)
	return strings.EqualFold(filepath.Clean(left), filepath.Clean(right))
}
