package tuf_test

import (
	"bytes"
	"bufio"
	"context"
	"crypto/sha256"
	"crypto/ed25519"
	"encoding/hex"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
	"time"

	"github.com/m4teaaja/Motchi/release/policy/tuf"
)

const strictEd25519CorpusSHA256 = "497283a3180b93273d0ee39e8b32bd7de49f3372e677d5df1eb0498879b2651e"

func decodeAdmissionHex(t *testing.T, value string) []byte {
	t.Helper()
	if value == "-" {
		return nil
	}
	b, err := hex.DecodeString(value)
	must(t, err)
	return b
}

func TestStrictEd25519Comparison(t *testing.T) {
	const input = "testdata/ed25519-admission.txt"
	corpus, err := os.ReadFile(input)
	must(t, err)
	if digest := sha256.Sum256(corpus); hex.EncodeToString(digest[:]) != strictEd25519CorpusSHA256 {
		t.Fatalf("Ed25519 corpus SHA-256 = %x, want %s", digest, strictEd25519CorpusSHA256)
	}

	scanner := bufio.NewScanner(bytes.NewReader(corpus))
	var expected strings.Builder
	seen := map[string]bool{}
	for scanner.Scan() {
		row := strings.Fields(scanner.Text())
		if len(row) != 6 || seen[row[0]] {
			t.Fatalf("malformed or duplicate fixture row %d", len(seen)+1)
		}
		seen[row[0]] = true
		key := ed25519.PublicKey(decodeAdmissionHex(t, row[1]))
		signature := decodeAdmissionHex(t, row[2])
		message := decodeAdmissionHex(t, row[3])
		keyOK := tuf.AdmitsEd25519Key(key)
		verified := keyOK && tuf.AdmitsEd25519Signature(signature) &&
			ed25519.Verify(key, message, signature)
		wantKey, err := strconv.ParseBool(row[4])
		must(t, err)
		wantVerify, err := strconv.ParseBool(row[5])
		must(t, err)
		if keyOK != wantKey || verified != wantVerify {
			t.Errorf("%s: key=%t verify=%t, want %t %t", row[0], keyOK, verified, wantKey, wantVerify)
		}
		fmt.Fprintf(&expected, "%s %s %s\n", row[0], row[4], row[5])
	}
	must(t, scanner.Err())
	if len(seen) != 955 {
		t.Fatalf("read %d fixtures, want 955", len(seen))
	}
	native := os.Getenv("MOTCHI_STRICT_ED25519_TEST_EXE")
	if native == "" {
		t.Log("955 Go admission vectors checked; native comparison NOT_RUN")
		return
	}
	if !filepath.IsAbs(native) {
		t.Fatal("MOTCHI_STRICT_ED25519_TEST_EXE must be an absolute path")
	}
	info, err := os.Stat(native)
	must(t, err)
	if !info.Mode().IsRegular() {
		t.Fatal("native comparison executable must be a regular file")
	}
	output := filepath.Join(t.TempDir(), "decisions.txt")
	ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
	defer cancel()
	must(t, exec.CommandContext(ctx, native, input, output).Run())
	info, err = os.Stat(output)
	must(t, err)
	if info.Size() > int64(expected.Len()*2) {
		t.Fatal("oversized native comparison output")
	}
	got, err := os.ReadFile(output)
	must(t, err)
	if strings.ReplaceAll(string(got), "\r\n", "\n") != expected.String() {
		t.Fatal("native and golden admission decisions differ")
	}
}
