package slice_test

import (
	"context"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/x509"
	"crypto/x509/pkix"
	"database/sql"
	"encoding/base64"
	"encoding/json"
	"encoding/pem"
	"errors"
	"fmt"
	"math/big"
	"net"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strings"
	"sync/atomic"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

// TestSliceDurablePostgres composes the unchanged S09a scenarios with the
// durable repository, independent protected checkpoint and denial journal.
func TestSliceDurablePostgres(t *testing.T) {
	bin := os.Getenv("MOTCHI_PG_TEST_BIN")
	if bin == "" {
		t.Skip("set MOTCHI_PG_TEST_BIN to the verified PostgreSQL 17.12 QA bin directory; durable slice assertions NOT_RUN")
	}
	ctx, cancel := context.WithTimeout(t.Context(), 3*time.Minute)
	defer cancel()
	// Every scenario gets its own clusters, store and harness, like the
	// in-memory slice: role denial, request counters and the device key must
	// not leak from one scenario into the next.
	prepare := func(t *testing.T, wrappers ...func(http.Handler) http.Handler) (*harness, *sql.DB) {
		t.Helper()
		fixture := newSignedFixture(t, slicePayload)
		store, db := newSliceDurableStore(t, ctx, bin, fixture)
		h := newHarnessWithFixture(t, fixture, store.V2Repository(), store, wrappers...)
		if err := store.AcceptInventoryPin(ctx); err != nil {
			t.Fatalf("accept active signed fixture inventory pin: %v", err)
		}
		return h, db
	}

	t.Run("accepted startup", func(t *testing.T) {
		h, db := prepare(t)
		cursor := auditCursor(t, ctx, db)
		runAllowedStartup(t, h)
		assertAuditTransitions(t, ctx, db, cursor, true, h)
	})
	t.Run("zero-byte denial", func(t *testing.T) {
		h, db := prepare(t)
		cursor := auditCursor(t, ctx, db)
		runZeroByteDenial(t, h)
		assertAuditTransitions(t, ctx, db, cursor, false, h)
	})
	t.Run("cancellation mid download", func(t *testing.T) {
		requestClosed := make(chan error, 1)
		cancelTarget := &atomic.Bool{}
		h, _ := prepare(t, func(next http.Handler) http.Handler {
			return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				if cancelTarget.Load() && strings.HasPrefix(r.URL.Path, "/v1/releases/targets/") {
					w = cancelAfterByteWriter{ResponseWriter: w, ctx: r.Context(), result: requestClosed}
				}
				next.ServeHTTP(w, r)
			})
		})
		h.requestClosed = requestClosed
		h.cancelTarget = cancelTarget
		runCancellationMidDownload(t, h)
	})
	t.Run("second startup downloads fresh", func(t *testing.T) {
		h, _ := prepare(t)
		runSecondStartupFresh(t, h)
	})
}

// The cluster, role, schema, checkpoint and journal arrangement below is a
// scoped copy of tests/integration/service/postgres_durable_integration_test.go.
func newSliceDurableStore(t *testing.T, ctx context.Context, bin string, fixture *signedFixture) (*svc.PostgresV2Store, *sql.DB) {
	t.Helper()
	version, err := exec.CommandContext(ctx, filepath.Join(bin, "postgres.exe"), "--version").CombinedOutput()
	if err != nil || !strings.Contains(string(version), "17.12") {
		t.Fatalf("MOTCHI_PG_TEST_BIN must identify PostgreSQL 17.12: %s", strings.TrimSpace(string(version)))
	}
	ca, cert, key := slicePGCertificate(t)
	primary := slicePGCluster(t, ctx, bin, filepath.Join(t.TempDir(), "primary"), ca, cert, key)
	checkpoint := slicePGCluster(t, ctx, bin, filepath.Join(t.TempDir(), "checkpoint"), ca, cert, key)
	admin := slicePGOpen(t, ctx, primary.endpoint(ca, "postgres", "postgres"))
	checkpointAdmin := slicePGOpen(t, ctx, checkpoint.endpoint(ca, "postgres", "postgres"))
	if _, err = checkpointAdmin.ExecContext(ctx, `CREATE ROLE motchi_checkpoint_owner NOLOGIN`); err != nil {
		t.Fatal("create checkpoint owner")
	}
	if _, err = checkpointAdmin.ExecContext(ctx, `CREATE ROLE motchi_checkpoint_runtime LOGIN PASSWORD '`+checkpoint.runtimePassword+`'`); err != nil {
		t.Fatal("create checkpoint runtime role")
	}
	if _, err = checkpointAdmin.ExecContext(ctx, `GRANT motchi_checkpoint_owner TO postgres`); err != nil {
		t.Fatal("grant checkpoint migration membership")
	}
	if _, err = checkpointAdmin.ExecContext(ctx, `GRANT CREATE ON DATABASE postgres TO motchi_checkpoint_owner`); err != nil {
		t.Fatal("grant checkpoint schema creation")
	}
	if err = (&svc.PostgresStore{DB: admin}).Migrate(ctx); err != nil {
		t.Fatalf("primary migration: %v", err)
	}
	if _, err = admin.ExecContext(ctx, `CREATE ROLE motchi_primary_runtime LOGIN PASSWORD '`+primary.runtimePassword+`'`); err != nil {
		t.Fatal("create primary runtime role")
	}
	for _, grant := range []string{
		`GRANT USAGE ON SCHEMA public TO motchi_primary_runtime`,
		`GRANT SELECT,INSERT,UPDATE ON public.accounts,public.devices,public.support_decisions TO motchi_primary_runtime`,
		`GRANT SELECT,INSERT,UPDATE,DELETE ON public.v2_accounts,public.v2_tokens,public.v2_token_tombstones,public.v2_discord_claims TO motchi_primary_runtime`,
		`GRANT SELECT,INSERT ON public.v2_audit_events TO motchi_primary_runtime`,
		`GRANT SELECT,UPDATE ON public.v2_audit_checkpoint,public.v2_service_state TO motchi_primary_runtime`,
	} {
		if _, err = admin.ExecContext(ctx, grant); err != nil {
			t.Fatalf("primary runtime grants: %v", err)
		}
	}
	checkpointAdminStore, err := svc.NewPostgresCheckpointStore(checkpointAdmin)
	if err != nil || checkpointAdminStore.Migrate(ctx) != nil {
		t.Fatal("checkpoint schema migration")
	}
	checkpointRuntime := slicePGOpen(t, ctx, checkpoint.endpoint(ca, "postgres", "motchi_checkpoint_runtime"))
	checkpointStore, err := svc.NewPostgresCheckpointStore(checkpointRuntime)
	if err != nil {
		t.Fatalf("runtime checkpoint store: %v", err)
	}
	journalPath := filepath.Join(t.TempDir(), "denial.journal")
	sliceGenesisJournal(t, journalPath)
	journal, err := svc.OpenDenialJournal(journalPath, 32, checkpointStore)
	if err != nil {
		t.Fatalf("open denial journal: %v", err)
	}
	t.Cleanup(func() {
		if err := journal.Close(); err != nil {
			t.Errorf("close denial journal: %v", err)
		}
	})
	runtimeDB := slicePGOpen(t, ctx, primary.endpoint(ca, "postgres", "motchi_primary_runtime"))
	store, err := svc.NewPostgresV2Store(runtimeDB, checkpointStore, journal)
	if err != nil {
		t.Fatalf("create PostgresV2Store: %v", err)
	}
	pin := fixture.rootID.SHA256
	if err = store.RequireInventoryPin(pin); err != nil {
		t.Fatalf("configure durable repository inventory pin: %v", err)
	}
	if err = store.Initialize(ctx); err != nil {
		t.Fatalf("initialize durable repository: %v", err)
	}
	return store, admin
}

type slicePG struct {
	bin, data                 string
	port                      int
	password, runtimePassword string
}

func slicePGCluster(t *testing.T, ctx context.Context, bin, data, ca, cert, key string) slicePG {
	t.Helper()
	for _, tool := range []string{"initdb.exe", "pg_ctl.exe", "postgres.exe"} {
		if info, err := os.Stat(filepath.Join(bin, tool)); err != nil || !info.Mode().IsRegular() {
			t.Fatalf("qualified PostgreSQL executable missing: %s", tool)
		}
	}
	if err := os.MkdirAll(data, 0700); err != nil {
		t.Fatal(err)
	}
	password, runtimePassword := slicePassword(t), slicePassword(t)
	passwordFile := filepath.Join(filepath.Dir(data), filepath.Base(data)+".password")
	if err := os.WriteFile(passwordFile, []byte(password+"\n"), 0600); err != nil {
		t.Fatal("write temporary init password")
	}
	if err := slicePGTool(ctx, bin, "initdb.exe", "-D", data, "-U", "postgres", "--pwfile="+passwordFile, "--auth-local=trust", "--auth-host=scram-sha-256", "--encoding=UTF8", "--no-locale"); err != nil {
		t.Fatalf("initdb: %v", err)
	}
	if err := os.Remove(passwordFile); err != nil {
		t.Fatal("remove init password")
	}
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	port := listener.Addr().(*net.TCPAddr).Port
	_ = listener.Close()
	conf := []string{"listen_addresses = '127.0.0.1'", fmt.Sprintf("port = %d", port), "ssl = on", "ssl_min_protocol_version = 'TLSv1.2'", "ssl_cert_file = " + slicePGQuote(cert), "ssl_key_file = " + slicePGQuote(key), "ssl_ca_file = " + slicePGQuote(ca), "password_encryption = 'scram-sha-256'", "max_connections = 32"}
	if err := os.WriteFile(filepath.Join(data, "postgresql.conf"), []byte(strings.Join(conf, "\n")+"\n"), 0600); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(data, "pg_hba.conf"), []byte("hostssl all all 127.0.0.1/32 scram-sha-256\n"), 0600); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() {
		stopCtx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
		defer cancel()
		status, statusErr := slicePGToolExit(stopCtx, bin, "pg_ctl.exe", "-D", data, "status")
		if statusErr != nil {
			t.Errorf("check PostgreSQL cluster before stop: %v", statusErr)
			return
		}
		if status == 3 {
			return
		}
		if status != 0 {
			t.Errorf("unexpected PostgreSQL status before stop: %d", status)
			return
		}
		if err := slicePGTool(stopCtx, bin, "pg_ctl.exe", "-D", data, "-m", "fast", "-w", "stop"); err != nil {
			t.Errorf("stop PostgreSQL cluster: %v", err)
			return
		}
		code, err := slicePGToolExit(stopCtx, bin, "pg_ctl.exe", "-D", data, "status")
		if err != nil || code != 3 {
			t.Errorf("verify PostgreSQL stopped: status=%d err=%v", code, err)
		}
	})
	if err := slicePGTool(ctx, bin, "pg_ctl.exe", "-D", data, "-l", filepath.Join(data, "postgres.log"), "-o", fmt.Sprintf("-h 127.0.0.1 -p %d", port), "-w", "start"); err != nil {
		log, _ := os.ReadFile(filepath.Join(data, "postgres.log"))
		t.Fatalf("start PostgreSQL: %v; server log: %s", err, strings.TrimSpace(string(log)))
	}
	return slicePG{bin: bin, data: data, port: port, password: password, runtimePassword: runtimePassword}
}

func (p slicePG) endpoint(ca, database, user string) svc.PostgresEndpoint {
	password := p.password
	if user != "postgres" {
		password = p.runtimePassword
	}
	return svc.PostgresEndpoint{Host: "127.0.0.1", Port: p.port, Database: database, User: user, Password: password, TLSRootCA: ca}
}
func slicePGOpen(t *testing.T, ctx context.Context, endpoint svc.PostgresEndpoint) *sql.DB {
	t.Helper()
	db, err := svc.OpenPostgresDatabase(ctx, endpoint, "s09-durable-slice")
	if err != nil {
		t.Fatalf("open local TLS PostgreSQL as %s", endpoint.User)
	}
	t.Cleanup(func() { _ = db.Close() })
	return db
}
func slicePGTool(ctx context.Context, bin, exe string, args ...string) error {
	code, err := slicePGToolExit(ctx, bin, exe, args...)
	if err != nil {
		return err
	}
	if code != 0 {
		return fmt.Errorf("%s exited %d", exe, code)
	}
	return nil
}
func slicePGToolExit(ctx context.Context, bin, exe string, args ...string) (int, error) {
	cmd := exec.CommandContext(ctx, filepath.Join(bin, exe), args...)
	sink, err := os.OpenFile(os.DevNull, os.O_WRONLY, 0)
	if err != nil {
		return -1, err
	}
	defer sink.Close()
	cmd.Stdout = sink
	cmd.Stderr = sink
	err = cmd.Run()
	if err == nil {
		return 0, nil
	}
	var exit *exec.ExitError
	if errors.As(err, &exit) {
		return exit.ExitCode(), nil
	}
	return -1, err
}
func slicePassword(t *testing.T) string {
	t.Helper()
	var b [32]byte
	if _, err := rand.Read(b[:]); err != nil {
		t.Fatal("generate test database password")
	}
	return base64.RawURLEncoding.EncodeToString(b[:])
}
func slicePGCertificate(t *testing.T) (string, string, string) {
	t.Helper()
	dir := t.TempDir()
	caKey, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	now := time.Now().UTC()
	serial, _ := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 120))
	caT := &x509.Certificate{SerialNumber: serial, Subject: pkix.Name{CommonName: "Motchi local PostgreSQL QA CA"}, NotBefore: now.Add(-time.Hour), NotAfter: now.Add(24 * time.Hour), IsCA: true, BasicConstraintsValid: true, KeyUsage: x509.KeyUsageCertSign | x509.KeyUsageCRLSign | x509.KeyUsageDigitalSignature}
	caDER, err := x509.CreateCertificate(rand.Reader, caT, caT, &caKey.PublicKey, caKey)
	if err != nil {
		t.Fatal(err)
	}
	serverKey, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	serial, _ = rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 120))
	serverT := &x509.Certificate{SerialNumber: serial, Subject: pkix.Name{CommonName: "localhost"}, DNSNames: []string{"localhost"}, IPAddresses: []net.IP{net.ParseIP("127.0.0.1")}, NotBefore: now.Add(-time.Hour), NotAfter: now.Add(24 * time.Hour), KeyUsage: x509.KeyUsageDigitalSignature, ExtKeyUsage: []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth}}
	serverDER, err := x509.CreateCertificate(rand.Reader, serverT, caT, &serverKey.PublicKey, caKey)
	if err != nil {
		t.Fatal(err)
	}
	ca, cert, key := filepath.Join(dir, "ca.crt"), filepath.Join(dir, "server.crt"), filepath.Join(dir, "server.key")
	write := func(path, kind string, b []byte) {
		if err := os.WriteFile(path, pem.EncodeToMemory(&pem.Block{Type: kind, Bytes: b}), 0600); err != nil {
			t.Fatal(err)
		}
	}
	write(ca, "CERTIFICATE", caDER)
	write(cert, "CERTIFICATE", serverDER)
	raw, err := x509.MarshalPKCS8PrivateKey(serverKey)
	if err != nil {
		t.Fatal(err)
	}
	write(key, "PRIVATE KEY", raw)
	return ca, cert, key
}
func slicePGQuote(path string) string {
	return "'" + strings.ReplaceAll(filepath.ToSlash(path), "'", "''") + "'"
}
func sliceGenesisJournal(t *testing.T, path string) {
	t.Helper()
	if err := os.MkdirAll(filepath.Dir(path), 0700); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(path, nil, 0600); err != nil {
		t.Fatal(err)
	}
	head, err := json.Marshal(struct {
		Generation uint64 `json:"g"`
		Sequence   uint64 `json:"s"`
		EventID    uint64 `json:"e"`
		Digest     string `json:"d"`
	}{Digest: strings.Repeat("0", 64)})
	if err != nil || os.WriteFile(path+".head", head, 0600) != nil {
		t.Fatal("write denial journal genesis head")
	}
}

func auditCursor(t *testing.T, ctx context.Context, db *sql.DB) int64 {
	t.Helper()
	var id int64
	if err := db.QueryRowContext(ctx, `SELECT COALESCE(max(sequence),0) FROM public.v2_audit_events`).Scan(&id); err != nil {
		t.Fatal(err)
	}
	return id
}

func assertAuditTransitions(t *testing.T, ctx context.Context, db *sql.DB, after int64, accepted bool, h *harness) {
	t.Helper()
	// Contract HTTP_V2.md transition table: helper poll claiming, verified
	// provider identity, and (for acceptance) issuance claim. Order is the
	// contract's phase order. Raw records are additionally scanned for secrets.
	rows, err := db.QueryContext(ctx, `SELECT convert_from(event_body,'UTF8') FROM public.v2_audit_events WHERE sequence>$1 ORDER BY sequence`, after)
	if err != nil {
		t.Fatalf("read durable audit: %v", err)
	}
	defer rows.Close()
	var actions, reasons []string
	var raw strings.Builder
	for rows.Next() {
		var body string
		if err := rows.Scan(&body); err != nil {
			t.Fatal(err)
		}
		raw.WriteString(body + "\n")
		var event struct{ Action, Outcome, Reason string }
		if err := json.Unmarshal([]byte(body), &event); err != nil {
			t.Fatalf("decode audit event: %v", err)
		}
		if strings.HasPrefix(event.Action, "discord.") {
			actions = append(actions, event.Action+"/"+event.Outcome)
			reasons = append(reasons, event.Reason)
		}
	}
	if err := rows.Err(); err != nil {
		t.Fatal(err)
	}
	secrets := h.secretsForAudit()
	if h.tokenCaptures.Load() == 0 {
		t.Fatal("no issued access token captured from a handler response for audit scan")
	}
	for _, secret := range append(secrets, qaSecret, qaBot, qaOAuthTok, "fixture-oauth-code", "claimToken=", "access_token", "qa-disposable-hwid") {
		if strings.Contains(raw.String(), secret) {
			t.Fatal("audit rows contain a captured or fixture secret")
		}
	}
	for _, body := range strings.Split(strings.TrimSpace(raw.String()), "\n") {
		if body == "" {
			continue
		}
		var value any
		if err := json.Unmarshal([]byte(body), &value); err != nil {
			t.Fatal(err)
		}
		if auditHasSensitiveField(value) {
			t.Fatal("audit row contains a token, code, secret, HWID, or path field")
		}
	}
	// Expected tuples come from the HTTP V2 transition table and its browser
	// transition clauses, not from observed output.
	contractSequence := []string{"discord.start/allow", "discord.callback/allow", "discord.confirm/allow", "discord.poll/allow", "discord.provider/allow", "discord.confirm/allow", "discord.poll/allow"}
	contractReasons := []string{"bound", "staged", "confirmed", "claimed", "identity_verified", "approved", "issuing"}
	extraTuples := []string{"discord.challenge/allow/created", "discord.device_registered/allow/approved", "discord.issue/allow/approved"}
	// Registration and issuance are required audited outcomes, while their
	// relative order is an implementation regression check rather than contract.
	if !accepted {
		for _, body := range strings.Split(strings.TrimSpace(raw.String()), "\n") {
			var event struct{ Action, Outcome string }
			if err := json.Unmarshal([]byte(body), &event); err != nil {
				t.Fatal(err)
			}
			if event.Outcome == "deny" || strings.HasPrefix(event.Action, "delivery.") {
				t.Fatalf("unexpected server-side decision in the zero-grant scenario: %s/%s", event.Action, event.Outcome)
			}
		}
	}
	if len(actions) != len(contractSequence)+len(extraTuples) {
		t.Fatalf("durable audit transition count=%d, want exactly %d: %v (%v)", len(actions), len(contractSequence)+len(extraTuples), actions, reasons)
	}
	sequence, sequenceReasons := make([]string, 0, len(contractSequence)), make([]string, 0, len(contractSequence))
	var extras []string
	for i, action := range actions {
		if action == "discord.challenge/allow" || action == "discord.device_registered/allow" || action == "discord.issue/allow" {
			extras = append(extras, action+"/"+reasons[i])
			continue
		}
		sequence = append(sequence, action)
		sequenceReasons = append(sequenceReasons, reasons[i])
	}
	if !equalStrings(sequence, contractSequence) || !equalStrings(sequenceReasons, contractReasons) {
		t.Fatalf("durable contract transition sequence=%v reasons=%v, want %v reasons %v", sequence, sequenceReasons, contractSequence, contractReasons)
	}
	if !equalStrings(sortedStrings(extras), sortedStrings(extraTuples)) {
		t.Fatalf("durable implementation regression tuples=%v, want %v", extras, extraTuples)
	}
}

func sortedStrings(values []string) []string {
	result := append([]string(nil), values...)
	sort.Strings(result)
	return result
}

func equalStrings(a, b []string) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

func auditHasSensitiveField(value any) bool {
	switch item := value.(type) {
	case map[string]any:
		for key, child := range item {
			normalized := strings.ToLower(key)
			if strings.Contains(normalized, "token") || strings.Contains(normalized, "code") || strings.Contains(normalized, "secret") || strings.Contains(normalized, "hwid") || strings.Contains(normalized, "path") {
				return true
			}
			if auditHasSensitiveField(child) {
				return true
			}
		}
	case []any:
		for _, child := range item {
			if auditHasSensitiveField(child) {
				return true
			}
		}
	}
	return false
}
