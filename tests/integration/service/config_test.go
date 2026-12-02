package service_test

import (
	"os"
	"path/filepath"
	"strings"
	"testing"

	svc "github.com/m4teaaja/Motchi/service"
)

func TestConfigRequiresExactRedirectAndDoesNotExposeValues(t *testing.T) {
	values := map[string]string{
		"DISCORD_CLIENT_ID": "fake-client-id", "DISCORD_CLIENT_SECRET": "fake-client-secret",
		"DISCORD_BOT_TOKEN": "fake-bot-token", "DISCORD_GUILD_ID": "9001",
		"DISCORD_ROLE_CUSTOMER": "1", "DISCORD_ROLE_BETA_TESTER": "2", "DISCORD_ROLE_DEVELOPER": "3", "DISCORD_ROLE_ADMIN": "4",
		"DISCORD_REDIRECT_URI": "https://motchi.example/v2/sessions/discord/callback", "MOTCHI_ENV": "qa",
		"MOTCHI_PUBLIC_URL": "https://motchi.example", "POSTGRES_HOST": "127.0.0.1", "POSTGRES_PORT": "5432",
		"POSTGRES_DB": "motchi_test", "POSTGRES_USER": "test-user", "POSTGRES_PASSWORD": "fake-db-password",
	}
	lookup := func(name string) (string, bool) { v, ok := values[name]; return v, ok }
	got, err := svc.LoadConfigFrom(lookup)
	if err != nil || got.DiscordClientSecret != "fake-client-secret" || got.DiscordRedirectURI != values["DISCORD_REDIRECT_URI"] {
		t.Fatalf("valid config rejected: config=%+v err=%v", got, err)
	}
	values["DISCORD_REDIRECT_URI"] = "https://attacker.example/callback"
	_, err = svc.LoadConfigFrom(lookup)
	if err == nil || strings.Contains(err.Error(), values["DISCORD_REDIRECT_URI"]) || strings.Contains(err.Error(), "fake-client-secret") {
		t.Fatalf("redirect failure leaked a value or was accepted: %v", err)
	}
}

func TestConfigLoadsDotEnvOutsideCheckoutAndEnvironmentWins(t *testing.T) {
	dir, err := os.MkdirTemp("", "motchi-config-")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = os.RemoveAll(dir) })
	path := filepath.Join(dir, "service.env")
	if err := os.WriteFile(path, []byte("MOTCHI_ENV=dotenv\nDISCORD_CLIENT_SECRET='file-secret'\n"), 0600); err != nil {
		t.Fatal(err)
	}
	values := map[string]string{"MOTCHI_ENV_FILE": path}
	for k, v := range map[string]string{
		"DISCORD_CLIENT_ID": "fake-client-id", "DISCORD_BOT_TOKEN": "fake-bot-token", "DISCORD_GUILD_ID": "9001",
		"DISCORD_ROLE_CUSTOMER": "1", "DISCORD_ROLE_BETA_TESTER": "2", "DISCORD_ROLE_DEVELOPER": "3", "DISCORD_ROLE_ADMIN": "4",
		"DISCORD_REDIRECT_URI": "https://motchi.example/v2/sessions/discord/callback", "MOTCHI_PUBLIC_URL": "https://motchi.example",
		"POSTGRES_HOST": "localhost", "POSTGRES_PORT": "5432", "POSTGRES_DB": "test", "POSTGRES_USER": "user", "POSTGRES_PASSWORD": "fake-password",
	} {
		values[k] = v
	}
	lookup := func(name string) (string, bool) { v, ok := values[name]; return v, ok }
	got, err := svc.LoadConfigFrom(lookup)
	if err != nil || got.Environment != "dotenv" || got.DiscordClientSecret != "file-secret" {
		t.Fatalf("dotenv config: %+v, %v", got, err)
	}
	values["MOTCHI_ENV"] = "process"
	got, err = svc.LoadConfigFrom(lookup)
	if err != nil || got.Environment != "process" {
		t.Fatalf("environment did not override dotenv: %+v, %v", got, err)
	}
}

func TestConfigV2QARepositoryFlagIsStrict(t *testing.T) {
	base := map[string]string{
		"DISCORD_CLIENT_ID": "fake-client-id", "DISCORD_CLIENT_SECRET": "fake-client-secret",
		"DISCORD_BOT_TOKEN": "fake-bot-token", "DISCORD_GUILD_ID": "9001",
		"DISCORD_ROLE_CUSTOMER": "1", "DISCORD_ROLE_BETA_TESTER": "2", "DISCORD_ROLE_DEVELOPER": "3", "DISCORD_ROLE_ADMIN": "4",
		"DISCORD_REDIRECT_URI": "https://motchi.example/v2/sessions/discord/callback", "MOTCHI_ENV": "development",
		"MOTCHI_PUBLIC_URL": "https://motchi.example", "POSTGRES_HOST": "127.0.0.1", "POSTGRES_PORT": "5432",
		"POSTGRES_DB": "motchi_test", "POSTGRES_USER": "test-user", "POSTGRES_PASSWORD": "fake-db-password",
	}
	load := func(v string) (svc.Config, error) {
		values := make(map[string]string, len(base)+1)
		for k, val := range base {
			values[k] = val
		}
		if v != "" {
			values["MOTCHI_V2_QA_REPOSITORY"] = v
		}
		return svc.LoadConfigFrom(func(name string) (string, bool) { val, ok := values[name]; return val, ok })
	}
	if got, err := load(""); err != nil || got.V2QARepository {
		t.Fatalf("absent flag defaulted enabled: %+v, %v", got, err)
	}
	if got, err := load("1"); err != nil || !got.V2QARepository {
		t.Fatalf("explicit 1 did not enable QA repository: %+v, %v", got, err)
	}
	if got, err := load("0"); err != nil || got.V2QARepository {
		t.Fatalf("explicit 0 enabled QA repository: %+v, %v", got, err)
	}
	if _, err := load("true"); err == nil || !strings.Contains(err.Error(), "MOTCHI_V2_QA_REPOSITORY") {
		t.Fatal("non-1/0 value was not rejected")
	}
}

func TestConfigV2QARepositoryEnvironmentWinsOverDotEnv(t *testing.T) {
	dir, err := os.MkdirTemp("", "motchi-config-")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = os.RemoveAll(dir) })
	path := filepath.Join(dir, "service.env")
	if err := os.WriteFile(path, []byte("MOTCHI_ENV=production\nMOTCHI_V2_QA_REPOSITORY=0\n"), 0600); err != nil {
		t.Fatal(err)
	}
	values := map[string]string{"MOTCHI_ENV_FILE": path}
	for k, v := range map[string]string{
		"DISCORD_CLIENT_ID": "fake-client-id", "DISCORD_CLIENT_SECRET": "fake-client-secret",
		"DISCORD_BOT_TOKEN": "fake-bot-token", "DISCORD_GUILD_ID": "9001",
		"DISCORD_ROLE_CUSTOMER": "1", "DISCORD_ROLE_BETA_TESTER": "2", "DISCORD_ROLE_DEVELOPER": "3", "DISCORD_ROLE_ADMIN": "4",
		"DISCORD_REDIRECT_URI": "https://motchi.example/v2/sessions/discord/callback", "MOTCHI_PUBLIC_URL": "https://motchi.example",
		"POSTGRES_HOST": "localhost", "POSTGRES_PORT": "5432", "POSTGRES_DB": "test", "POSTGRES_USER": "user", "POSTGRES_PASSWORD": "fake-password",
	} {
		values[k] = v
	}
	lookup := func(name string) (string, bool) { v, ok := values[name]; return v, ok }
	// The dotenv file alone supplies the two V2 gate inputs.
	got, err := svc.LoadConfigFrom(lookup)
	if err != nil || got.Environment != "production" || got.V2QARepository {
		t.Fatalf("dotenv gate baseline: %+v, %v", got, err)
	}
	// Environment values override the dotenv values independently, so a
	// conflicting source pair resolves to the process environment.
	values["MOTCHI_ENV"] = "development"
	values["MOTCHI_V2_QA_REPOSITORY"] = "1"
	got, err = svc.LoadConfigFrom(lookup)
	if err != nil || got.Environment != "development" || !got.V2QARepository {
		t.Fatalf("environment did not override dotenv gate inputs: %+v, %v", got, err)
	}
}

func TestConfigRejectsDotEnvFileInsideCheckout(t *testing.T) {
	dir, err := os.MkdirTemp(".", "motchi-config-inside-")
	if err != nil {
		t.Fatal(err)
	}
	defer func() { _ = os.RemoveAll(dir) }()
	path, err := filepath.Abs(filepath.Join(dir, "service.env"))
	if err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(path, []byte("DISCORD_CLIENT_SECRET=disposable\n"), 0600); err != nil {
		t.Fatal(err)
	}
	_, err = svc.LoadConfigFrom(func(key string) (string, bool) {
		if key == "MOTCHI_ENV_FILE" {
			return path, true
		}
		return "", false
	})
	if err == nil || !strings.Contains(err.Error(), "outside the repository") || strings.Contains(err.Error(), "disposable") {
		t.Fatalf("in-repository dotenv was accepted or leaked a value: %v", err)
	}
}

func TestDurableConfigRequiresSeparateNormalizedPostgresEngines(t *testing.T) {
	dir := t.TempDir()
	write := func(name string) string {
		t.Helper()
		path := filepath.Join(dir, name)
		if err := os.WriteFile(path, []byte("disposable QA fixture\n"), 0600); err != nil {
			t.Fatal(err)
		}
		return path
	}
	spool := filepath.Join(dir, "spool")
	inventory := filepath.Join(dir, "inventory")
	if err := os.Mkdir(spool, 0700); err != nil {
		t.Fatal(err)
	}
	if err := os.Mkdir(inventory, 0755); err != nil {
		t.Fatal(err)
	}
	journal := write("audit.journal")
	write("audit.journal.head")
	values := map[string]string{
		"DISCORD_CLIENT_ID": "fake-client-id", "DISCORD_CLIENT_SECRET": "fake-client-secret",
		"DISCORD_BOT_TOKEN": "fake-bot-token", "DISCORD_GUILD_ID": "9001",
		"DISCORD_ROLE_CUSTOMER": "1", "DISCORD_ROLE_BETA_TESTER": "2", "DISCORD_ROLE_DEVELOPER": "3", "DISCORD_ROLE_ADMIN": "4",
		"DISCORD_REDIRECT_URI": "https://motchi.example/v2/sessions/discord/callback", "MOTCHI_ENV": "development",
		"MOTCHI_PUBLIC_URL": "https://motchi.example", "POSTGRES_HOST": "LOCALHOST.", "POSTGRES_PORT": "5432",
		"POSTGRES_DB": "primary", "POSTGRES_USER": "primary-user", "POSTGRES_PASSWORD": "fake-primary-password",
		"POSTGRES_TLS_ROOT_CA":     write("primary-ca.pem"),
		"CHECKPOINT_POSTGRES_HOST": "localhost", "CHECKPOINT_POSTGRES_PORT": "5432",
		"CHECKPOINT_POSTGRES_DB": "different-database", "CHECKPOINT_POSTGRES_USER": "checkpoint-user",
		"CHECKPOINT_POSTGRES_PASSWORD": "fake-checkpoint-password", "CHECKPOINT_POSTGRES_TLS_ROOT_CA": write("checkpoint-ca.pem"),
		"MOTCHI_AUDIT_JOURNAL": journal, "MOTCHI_SPOOL_DIR": spool, "MOTCHI_RELEASE_INVENTORY_DIR": inventory,
		"MOTCHI_RELEASE_INDEX_SHA256": strings.Repeat("a", 64), "MOTCHI_BIND_PUBLIC": "127.0.0.1:18443",
		"MOTCHI_BIND_INTERNAL": "127.0.0.1:18444", "MOTCHI_TLS_CERT_FILE": write("service.crt"),
		"MOTCHI_TLS_KEY_FILE": write("service.key"), "MOTCHI_V2_BINDING_KEY": strings.Repeat("b", 64),
	}
	lookup := func(name string) (string, bool) { value, ok := values[name]; return value, ok }
	if _, err := svc.LoadDurableConfigFrom(lookup); err == nil || !strings.Contains(err.Error(), "engines must be separate") {
		t.Fatalf("same normalized host and port were accepted for distinct databases: %v", err)
	}

	values["CHECKPOINT_POSTGRES_HOST"] = "127.0.0.1"
	values["POSTGRES_HOST"] = "127.0.0.1"
	if _, err := svc.LoadDurableConfigFrom(lookup); err == nil || !strings.Contains(err.Error(), "engines must be separate") {
		t.Fatalf("same host and port with a different database were accepted: %v", err)
	}

	values["CHECKPOINT_POSTGRES_PORT"] = "5433"
	if _, err := svc.LoadDurableConfigFrom(lookup); err != nil {
		t.Fatalf("distinct PostgreSQL ports on the same host were rejected: %v", err)
	}
}
