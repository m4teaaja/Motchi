package service_test

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"io"
	"math/big"
	"net/http"
	"net/http/httptest"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

func TestAuthenticatedProxyIngressRejectsUntrustedOrAmbiguousSource(t *testing.T) {
	ca, pin, clientCert, otherCert := proxyTestCertificates(t)
	app := &svc.Server{Config: svc.ServerConfig{RequireProxySource: true, ProxyClientCertSHA256: pin}}
	server := startProxyIngressTestServer(t, app.Handler(), ca, pin)
	client := proxyTestHTTPClient(t, server, clientCert)

	for _, test := range []struct {
		name    string
		headers map[string][]string
	}{
		{name: "missing source"},
		{name: "duplicate source", headers: map[string][]string{"X-Motchi-Client-IP": {"198.51.100.1", "198.51.100.2"}}},
		{name: "noncanonical source", headers: map[string][]string{"X-Motchi-Client-IP": {"198.051.100.1"}}},
		{name: "loopback source", headers: map[string][]string{"X-Motchi-Client-IP": {"127.0.0.1"}}},
		{name: "source list", headers: map[string][]string{"X-Motchi-Client-IP": {"198.51.100.1, 198.51.100.2"}}},
		{name: "spoofable forwarded header", headers: map[string][]string{"X-Motchi-Client-IP": {"198.51.100.1"}, "X-Forwarded-For": {"203.0.113.8"}}},
		{name: "unrecognized forwarding header", headers: map[string][]string{"X-Motchi-Client-IP": {"198.51.100.1"}, "X-Forwarded-Prefix": {"/v2"}}},
	} {
		t.Run(test.name, func(t *testing.T) {
			request, err := http.NewRequest(http.MethodGet, server.URL+"/", nil)
			if err != nil {
				t.Fatal(err)
			}
			for name, values := range test.headers {
				for _, value := range values {
					request.Header.Add(name, value)
				}
			}
			response, err := client.Do(request)
			if err != nil {
				t.Fatal(err)
			}
			defer response.Body.Close()
			if response.StatusCode != http.StatusForbidden {
				t.Fatalf("status=%d, want 403", response.StatusCode)
			}
		})
	}

	wrongClient := proxyTestHTTPClient(t, server, otherCert)
	request, _ := http.NewRequest(http.MethodGet, server.URL+"/", nil)
	request.Header.Set("X-Motchi-Client-IP", "198.51.100.1")
	if response, err := wrongClient.Do(request); err == nil {
		response.Body.Close()
		t.Fatal("different client certificate completed the pinned mTLS handshake")
	}
	if response, err := server.Client().Get(server.URL + "/"); err == nil {
		response.Body.Close()
		t.Fatal("client without a certificate completed the mTLS handshake")
	}

	validRequest, _ := http.NewRequest(http.MethodGet, server.URL+"/", nil)
	validRequest.Header.Set("X-Motchi-Client-IP", "198.51.100.1")
	response, err := client.Do(validRequest)
	if err != nil {
		t.Fatal(err)
	}
	defer response.Body.Close()
	if response.StatusCode != http.StatusServiceUnavailable {
		t.Fatalf("valid pinned proxy source did not reach the public handler: status=%d", response.StatusCode)
	}
}

func TestAuthenticatedProxySourceKeepsQ08BucketsDistinctBehindLoopback(t *testing.T) {
	f := setup(t)
	secondInput := loginRequest(issueChallenge(t, f), secondDevice(t, f, "customer-role"), "second-signal")
	secondInput.Code = "other-code"
	second, err := f.identity.Login(t.Context(), secondInput)
	if err != nil {
		t.Fatal(err)
	}
	inv := &inventory{channel: svc.Stable}
	inv.makeBlob("authorized-runtime")
	app := &svc.Server{Identity: f.identity, Inventory: inv, Config: svc.ServerConfig{
		ListenerMode: svc.PublicListenerV1, RequireProxySource: true,
		BearerMissIngress: svc.NewAdmission(svc.AdmissionConfig{PerSource: 2, Shared: 16, MaxBuckets: 16}, nil),
	}}
	ca, pin, proxyCert, _ := proxyTestCertificates(t)
	app.Config.ProxyClientCertSHA256 = pin
	server := startProxyIngressTestServer(t, app.Handler(), ca, pin)
	client := proxyTestHTTPClient(t, server, proxyCert)
	target := "/v1/releases/targets/" + inv.blob.SHA256 + ".motchi.exe"

	for range 2 {
		response := proxyRequest(t, client, server.URL+target, "Bearer invalid", "198.51.100.11")
		response.Body.Close()
		if response.StatusCode != http.StatusUnauthorized {
			t.Fatalf("source bucket did not admit its configured units: status=%d", response.StatusCode)
		}
	}
	limited := proxyRequest(t, client, server.URL+target, "Bearer invalid", "198.51.100.11")
	limited.Body.Close()
	if limited.StatusCode != http.StatusTooManyRequests {
		t.Fatalf("exhausted authenticated source status=%d, want 429", limited.StatusCode)
	}
	otherSourceMiss := proxyRequest(t, client, server.URL+target, "Bearer invalid", "198.51.100.12")
	otherSourceMiss.Body.Close()
	if otherSourceMiss.StatusCode != http.StatusUnauthorized {
		t.Fatalf("unrelated source shared the exhausted miss bucket: status=%d, want 401", otherSourceMiss.StatusCode)
	}

	allowed := proxyRequest(t, client, server.URL+target, "Bearer "+second.AccessToken, "198.51.100.12")
	body, err := io.ReadAll(allowed.Body)
	allowed.Body.Close()
	if err != nil || allowed.StatusCode != http.StatusOK || string(body) != "authorized-runtime" {
		t.Fatalf("unrelated authorized source was starved: status=%d body=%q", allowed.StatusCode, body)
	}
}

func proxyTestCertificates(t *testing.T) (*x509.CertPool, [32]byte, tls.Certificate, tls.Certificate) {
	t.Helper()
	now := time.Now()
	caKey, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	caTemplate := &x509.Certificate{SerialNumber: big.NewInt(1), Subject: pkix.Name{CommonName: "Motchi QA ingress test CA"},
		NotBefore: now.Add(-time.Minute), NotAfter: now.Add(time.Hour), IsCA: true, BasicConstraintsValid: true,
		KeyUsage: x509.KeyUsageCertSign | x509.KeyUsageCRLSign | x509.KeyUsageDigitalSignature}
	caDER, err := x509.CreateCertificate(rand.Reader, caTemplate, caTemplate, &caKey.PublicKey, caKey)
	if err != nil {
		t.Fatal(err)
	}
	caCert, err := x509.ParseCertificate(caDER)
	if err != nil {
		t.Fatal(err)
	}
	pool := x509.NewCertPool()
	pool.AddCert(caCert)
	makeClient := func(serial int64) (tls.Certificate, [32]byte) {
		key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
		if err != nil {
			t.Fatal(err)
		}
		template := &x509.Certificate{SerialNumber: big.NewInt(serial), Subject: pkix.Name{CommonName: "Motchi QA proxy"},
			NotBefore: now.Add(-time.Minute), NotAfter: now.Add(time.Hour), KeyUsage: x509.KeyUsageDigitalSignature,
			ExtKeyUsage: []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}}
		der, err := x509.CreateCertificate(rand.Reader, template, caCert, &key.PublicKey, caKey)
		if err != nil {
			t.Fatal(err)
		}
		leaf, err := x509.ParseCertificate(der)
		if err != nil {
			t.Fatal(err)
		}
		certificate := tls.Certificate{Certificate: [][]byte{der, caDER}, PrivateKey: key, Leaf: leaf}
		return certificate, sha256.Sum256(der)
	}
	client, pin := makeClient(2)
	other, _ := makeClient(3)
	return pool, pin, client, other
}

func startProxyIngressTestServer(t *testing.T, handler http.Handler, ca *x509.CertPool, pin [32]byte) *httptest.Server {
	t.Helper()
	server := httptest.NewUnstartedServer(handler)
	server.TLS = &tls.Config{MinVersion: tls.VersionTLS12, ClientAuth: tls.RequireAndVerifyClientCert, ClientCAs: ca,
		VerifyConnection: func(state tls.ConnectionState) error { return svc.VerifyIngressProxyClient(state, pin) }}
	server.StartTLS()
	t.Cleanup(server.Close)
	return server
}

func proxyTestHTTPClient(t *testing.T, server *httptest.Server, certificate tls.Certificate) *http.Client {
	t.Helper()
	base := server.Client()
	transport, ok := base.Transport.(*http.Transport)
	if !ok {
		t.Fatal("httptest client transport is not HTTP")
	}
	transport = transport.Clone()
	transport.TLSClientConfig = transport.TLSClientConfig.Clone()
	transport.TLSClientConfig.Certificates = []tls.Certificate{certificate}
	baseCopy := *base
	baseCopy.Transport = transport
	t.Cleanup(func() { transport.CloseIdleConnections() })
	return &baseCopy
}

func proxyRequest(t *testing.T, client *http.Client, target, authorization, source string) *http.Response {
	t.Helper()
	request, err := http.NewRequest(http.MethodGet, target, nil)
	if err != nil {
		t.Fatal(err)
	}
	request.Header.Set("Authorization", authorization)
	request.Header.Set("X-Motchi-Client-IP", source)
	response, err := client.Do(request)
	if err != nil {
		t.Fatal(err)
	}
	return response
}
