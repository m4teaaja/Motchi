package provisioner_test

import (
	"context"
	"crypto/x509"
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	"github.com/m4teaaja/Motchi/client/provisioner"
)

const fixtureToken = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
const requestID = "11111111111111111111111111111111"

func responseHeaders(w http.ResponseWriter, media string) {
	h := w.Header()
	h.Set("X-Request-ID", requestID)
	h.Set("Cache-Control", "no-store")
	h.Set("X-Content-Type-Options", "nosniff")
	if media != "" {
		h.Set("Content-Type", media)
	}
}
func tlsClient(t *testing.T, s *httptest.Server, trust bool) *provisioner.HTTPClient {
	t.Helper()
	roots := x509.NewCertPool()
	if trust {
		roots.AddCert(s.Certificate())
	}
	c, err := provisioner.NewHTTPClient(provisioner.HTTPConfig{Origin: s.URL, RootCAs: roots, Timeout: 5 * time.Second,
		TrustedNow: func() time.Time { return fixtureNow }})
	must(t, err)
	t.Cleanup(c.CloseIdleConnections)
	return c
}

func TestHTTPTrustURLAndRouteLimits(t *testing.T) {
	ctx := bounded(t)
	t.Run("trusted and exact origin", func(t *testing.T) {
		s := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			if r.URL.EscapedPath() != "/v1/releases/metadata/timestamp.json" || r.Header.Get("Authorization") != "Bearer "+fixtureToken {
				t.Error("incorrect route or authorization")
			}
			responseHeaders(w, "application/json")
			_, _ = io.WriteString(w, "signed-bytes")
		}))
		defer s.Close()
		c := tlsClient(t, s, true)
		data, err := c.Metadata(ctx, []byte(fixtureToken), "timestamp.json")
		must(t, err)
		if string(data) != "signed-bytes" {
			t.Fatal("metadata changed in transport")
		}
		for _, path := range []string{s.URL + "/timestamp.json", "%2f", "../timestamp.json", "timestamp.json?x=1"} {
			_, err = c.Metadata(ctx, []byte(fixtureToken), path)
			code(t, err, provisioner.CodeInvalidInput)
		}
		c = tlsClient(t, s, false)
		_, err = c.Metadata(ctx, []byte(fixtureToken), "timestamp.json")
		code(t, err, provisioner.CodeTLSIdentity)
	})
	t.Run("redirect", func(t *testing.T) {
		s := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			if r.URL.Path != "/v1/releases/metadata/timestamp.json" {
				t.Error("redirect followed")
			}
			w.Header().Set("Location", "/elsewhere")
			w.WriteHeader(http.StatusFound)
		}))
		defer s.Close()
		_, err := tlsClient(t, s, true).Metadata(ctx, []byte(fixtureToken), "timestamp.json")
		code(t, err, provisioner.CodeRedirectRefused)
	})
	t.Run("distinct caps", func(t *testing.T) {
		s := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			responseHeaders(w, "application/json")
			var size int
			switch r.URL.Path {
			case "/v1/me":
				size = 4097
			case "/v1/releases/metadata/timestamp.json":
				size = provisioner.MaxMetadataBytes + 1
			default:
				t.Error("unexpected route")
			}
			w.Header().Set("Content-Length", fmt.Sprint(size))
			_, _ = io.WriteString(w, strings.Repeat("x", size))
		}))
		defer s.Close()
		c := tlsClient(t, s, true)
		_, err := c.AuthorizeTarget(ctx, []byte(fixtureToken), provisioner.Stable, target)
		code(t, err, provisioner.CodeResponseTooLarge)
		_, err = c.Metadata(ctx, []byte(fixtureToken), "timestamp.json")
		code(t, err, provisioner.CodeResponseTooLarge)
	})
}

func TestHTTPStalledHeadersAndBodyCancel(t *testing.T) {
	for _, body := range []bool{false, true} {
		t.Run(fmt.Sprint("body=", body), func(t *testing.T) {
			ctx := bounded(t)
			started := make(chan struct{})
			s := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				if body {
					responseHeaders(w, "application/json")
					w.Header().Set("Content-Length", "8")
					_, _ = io.WriteString(w, "x")
					w.(http.Flusher).Flush()
				}
				close(started)
				select {
				case <-r.Context().Done():
				case <-ctx.Done():
				}
			}))
			defer s.Close()
			c := tlsClient(t, s, true)
			req, cancel := context.WithCancel(ctx)
			defer cancel()
			result := make(chan error, 1)
			go func() { _, err := c.Metadata(req, []byte(fixtureToken), "timestamp.json"); result <- err }()
			receive(t, ctx, started)
			cancel()
			code(t, receive(t, ctx, result), provisioner.CodeCancelled)
		})
	}
}

func TestPlainHTTPRequiresExplicitLiteralLoopbackFixture(t *testing.T) {
	for _, tc := range []struct {
		origin      string
		allow, want bool
	}{
		{"http://127.0.0.1:1234", false, false},
		{"http://127.0.0.1:1234", true, true},
		{"http://[::1]:1234", true, true},
		{"http://localhost:1234", true, false},
		{"http://192.0.2.1:1234", true, false},
	} {
		c, err := provisioner.NewHTTPClient(provisioner.HTTPConfig{Origin: tc.origin, AllowPlaintextLoopbackFixture: tc.allow})
		if (err == nil) != tc.want {
			t.Fatalf("origin %s, fixture=%v: %v", tc.origin, tc.allow, err)
		}
		if c != nil {
			c.CloseIdleConnections()
		}
	}
}

func TestTargetGrantWithdrawalAndTruncatedBody(t *testing.T) {
	ctx := bounded(t)
	for _, denied := range []bool{true, false} {
		t.Run(fmt.Sprint("denied=", denied), func(t *testing.T) {
			s := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				if r.URL.Path != "/v1/releases/targets/"+target || r.Header.Get("Authorization") != "Bearer "+fixtureToken {
					t.Error("authorizing the wrong target")
				}
				if denied {
					responseHeaders(w, "application/json")
					w.WriteHeader(http.StatusForbidden)
					_, _ = fmt.Fprintf(w, `{"error":"forbidden","requestId":%q}`, requestID)
					return
				}
				responseHeaders(w, "application/octet-stream")
				w.Header().Set("Content-Length", fmt.Sprint(len(payload)))
				_, _ = w.Write(payload[:1])
			}))
			defer s.Close()
			c := tlsClient(t, s, true)
			var dst strings.Builder
			err := c.Download(ctx, []byte(fixtureToken), target, int64(len(payload)), &dst)
			if denied {
				code(t, err, provisioner.CodeNotEntitled)
				if dst.Len() != 0 {
					t.Fatal("denial delivered artifact bytes")
				}
			} else {
				code(t, err, provisioner.CodeTruncated)
			}
		})
	}
}
