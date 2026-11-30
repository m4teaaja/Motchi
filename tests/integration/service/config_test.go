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
		"DISCORD_BOT_TOKEN": "fake-bot-token", "DISCORD_GUILD_ID": "123456789012345678",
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
		"DISCORD_CLIENT_ID": "fake-client-id", "DISCORD_BOT_TOKEN": "fake-bot-token", "DISCORD_GUILD_ID": "123456789012345678",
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
