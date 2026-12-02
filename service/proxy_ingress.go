package service

import (
	"context"
	"crypto/sha256"
	"crypto/subtle"
	"crypto/tls"
	"errors"
	"net/http"
	"net/netip"
	"strings"
)

type proxySourceContextKey struct{}

// VerifyIngressProxyClient is used by both the TLS handshake and request
// middleware. The leaf certificate must chain to the configured QA client CA
// and match its separately pinned SHA-256 digest.
func VerifyIngressProxyClient(state tls.ConnectionState, expectedSHA256 [32]byte) error {
	if expectedSHA256 == ([32]byte{}) || len(state.PeerCertificates) == 0 || len(state.VerifiedChains) == 0 {
		return errors.New("untrusted ingress client")
	}
	actual := sha256.Sum256(state.PeerCertificates[0].Raw)
	if subtle.ConstantTimeCompare(actual[:], expectedSHA256[:]) != 1 {
		return errors.New("untrusted ingress client")
	}
	return nil
}

func requireAuthenticatedProxySource(expectedSHA256 [32]byte, next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		source, ok := authenticatedProxySource(r, expectedSHA256)
		if !ok {
			common(w)
			w.Header().Set("X-Request-ID", requestID())
			fail(w, http.StatusForbidden, "invalid_request", 0)
			return
		}
		ctx := context.WithValue(r.Context(), proxySourceContextKey{}, source)
		next.ServeHTTP(w, r.WithContext(ctx))
	})
}

func authenticatedProxySourceFromContext(ctx context.Context) string {
	source, _ := ctx.Value(proxySourceContextKey{}).(string)
	return source
}

func authenticatedProxySource(r *http.Request, expectedSHA256 [32]byte) (string, bool) {
	if r.TLS == nil || VerifyIngressProxyClient(*r.TLS, expectedSHA256) != nil {
		return "", false
	}
	peer, err := netip.ParseAddrPort(r.RemoteAddr)
	if err != nil || !peer.Addr().Unmap().IsLoopback() {
		return "", false
	}
	for name, values := range r.Header {
		header := strings.ToLower(name)
		if len(values) != 0 && (header == "forwarded" || strings.HasPrefix(header, "x-forwarded-") ||
			header == "x-real-ip" || header == "true-client-ip" || header == "cf-connecting-ip") {
			return "", false
		}
	}
	values := r.Header.Values("X-Motchi-Client-IP")
	if len(values) != 1 || len(values[0]) == 0 || len(values[0]) > 64 {
		return "", false
	}
	address, err := netip.ParseAddr(values[0])
	if err != nil || address.Zone() != "" {
		return "", false
	}
	address = address.Unmap()
	if !address.IsGlobalUnicast() || values[0] != address.String() {
		return "", false
	}
	return address.String(), true
}
