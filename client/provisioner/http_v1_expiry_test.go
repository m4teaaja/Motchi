package provisioner

import (
	"context"
	"crypto/x509"
	"errors"
	"fmt"
	"net/http"
	"net/http/httptest"
	"sync/atomic"
	"testing"
	"time"
)

func expiryResponseHeaders(w http.ResponseWriter) {
	w.Header().Set("X-Request-ID", "11111111111111111111111111111111")
	w.Header().Set("Cache-Control", "no-store")
	w.Header().Set("X-Content-Type-Options", "nosniff")
	w.Header().Set("Content-Type", "application/json")
}

func TestExpiredAuthAndMeResponsesNeverPublishEntitlements(t *testing.T) {
	trusted := time.Date(2026, 11, 30, 12, 0, 0, 0, time.UTC)
	for _, tc := range []struct {
		name, path string
		status     int
		body       func(time.Time) string
	}{
		{"created-at-equality", "/v1/sessions", http.StatusCreated, func(x time.Time) string {
			return fmt.Sprintf(`{"accessToken":"%s","account":"alice","entitlements":["stable"],"expiresAt":%q}`, "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", x.Format(time.RFC3339Nano))
		}},
		{"me-at-equality", "/v1/me", http.StatusOK, func(x time.Time) string {
			return fmt.Sprintf(`{"account":"alice","entitlements":["stable"],"expiresAt":%q}`, x.Format(time.RFC3339Nano))
		}},
	} {
		t.Run(tc.name, func(t *testing.T) {
			var requests atomic.Int32
			s := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				requests.Add(1)
				if r.URL.Path != tc.path {
					t.Errorf("unexpected request %s", r.URL.Path)
				}
				expiryResponseHeaders(w)
				w.WriteHeader(tc.status)
				_, _ = w.Write([]byte(tc.body(trusted)))
			}))
			defer s.Close()
			roots := x509.NewCertPool()
			roots.AddCert(s.Certificate())
			c, err := NewHTTPClient(HTTPConfig{Origin: s.URL, RootCAs: roots, TrustedNow: func() time.Time { return trusted }})
			if err != nil {
				t.Fatal(err)
			}
			defer c.CloseIdleConnections()
			if tc.path == "/v1/sessions" {
				_, channels, err := c.authenticateV1(context.Background(), DeviceCredential([]byte{5, 'a', 'l', 'i', 'c', 'e', 1, 0, 'x'}))
				var failureValue *Failure
				if !errors.As(err, &failureValue) || failureValue.Code != CodeProtocolViolation || len(channels) != 0 || requests.Load() != 1 {
					t.Fatalf("expired session published channels: %v %v", channels, err)
				}
			} else {
				channels, err := c.currentEntitlements(context.Background(), Session("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"))
				var failureValue *Failure
				if !errors.As(err, &failureValue) || failureValue.Code != CodeProtocolViolation || len(channels) != 0 || requests.Load() != 1 {
					t.Fatalf("expired /me published channels: %v %v", channels, err)
				}
			}
		})
	}
}
