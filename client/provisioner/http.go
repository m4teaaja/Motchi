package provisioner

import (
	"context"
	"crypto/sha256"
	"crypto/tls"
	"crypto/x509"
	"errors"
	"io"
	"net"
	"net/http"
	"net/url"
	"strings"
	"sync"
	"time"
)

const (
	HTTPConnectTimeout = 5 * time.Second
	HTTPRequestTimeout = 30 * time.Second
	MaxMetadataBytes   = 1 << 20
	MaxTargetBytes     = MaxArtifactBytes
	maxJSONBytes       = 4096
	maxErrorBytes      = 1024
)

type HTTPConfig struct {
	Origin                        string
	RootCAs                       *x509.CertPool
	Timeout                       time.Duration
	ConnectTimeout                time.Duration
	AllowPlaintextLoopbackFixture bool
	// TrustedNow is supplied by the enrolled trusted-clock policy. The default
	// is suitable only for explicit local fixtures.
	TrustedNow func() time.Time
}

type HTTPClient struct {
	origin       *url.URL
	client       *http.Client
	now          func() time.Time
	useV2        bool
	grantsMu     sync.Mutex
	grantsDigest [32]byte
	grants       []Channel
	grantsReady  bool
}

func (c *HTTPClient) rememberCurrentGrants(token []byte, grants []Channel) {
	c.grantsMu.Lock()
	defer c.grantsMu.Unlock()
	c.grantsDigest = sha256.Sum256(token)
	c.grants = append(c.grants[:0], grants...)
	c.grantsReady = true
}

func (c *HTTPClient) takeCurrentGrants(token []byte) ([]Channel, bool) {
	c.grantsMu.Lock()
	defer c.grantsMu.Unlock()
	if !c.grantsReady || c.grantsDigest != sha256.Sum256(token) {
		return nil, false
	}
	grants := append([]Channel(nil), c.grants...)
	c.grantsDigest = [32]byte{}
	c.grants = nil
	c.grantsReady = false
	return grants, true
}

func (c *HTTPClient) clearCurrentGrants() {
	c.grantsMu.Lock()
	c.grantsDigest = [32]byte{}
	c.grants = nil
	c.grantsReady = false
	c.grantsMu.Unlock()
}

func NewHTTPClient(cfg HTTPConfig) (*HTTPClient, error) {
	u, err := url.Parse(cfg.Origin)
	if err != nil || u.Hostname() == "" || u.User != nil || u.RawQuery != "" || u.ForceQuery ||
		strings.Contains(cfg.Origin, "#") || (u.Path != "" && u.Path != "/") || u.RawPath != "" {
		return nil, failure(StageAuthenticate, CodeInvalidInput, nil)
	}
	if ip := net.ParseIP(u.Hostname()); u.Scheme != "https" &&
		!(u.Scheme == "http" && cfg.AllowPlaintextLoopbackFixture && ip != nil && ip.IsLoopback()) {
		return nil, failure(StageAuthenticate, CodeTLSIdentity, nil)
	}
	if u.Scheme == "https" && cfg.RootCAs == nil {
		return nil, failure(StageAuthenticate, CodeInvalidInput, nil)
	}
	var roots *x509.CertPool
	if cfg.RootCAs != nil {
		roots = cfg.RootCAs.Clone()
	}
	if cfg.Timeout == 0 {
		cfg.Timeout = HTTPRequestTimeout
	}
	if cfg.ConnectTimeout == 0 {
		cfg.ConnectTimeout = HTTPConnectTimeout
	}
	if cfg.Timeout <= 0 || cfg.Timeout > HTTPRequestTimeout || cfg.ConnectTimeout <= 0 || cfg.ConnectTimeout > HTTPConnectTimeout {
		return nil, failure(StageAuthenticate, CodeInvalidInput, nil)
	}
	transport := &http.Transport{
		TLSClientConfig:     &tls.Config{MinVersion: tls.VersionTLS12, RootCAs: roots, ServerName: u.Hostname()},
		TLSHandshakeTimeout: cfg.ConnectTimeout, ResponseHeaderTimeout: cfg.Timeout,
		MaxResponseHeaderBytes: 16 << 10,
		MaxConnsPerHost:        2, MaxIdleConnsPerHost: 2, IdleConnTimeout: 30 * time.Second,
		DisableCompression: true,
		Proxy:              nil,
		DialContext:        (&net.Dialer{Timeout: cfg.ConnectTimeout, KeepAlive: 30 * time.Second}).DialContext,
	}
	now := cfg.TrustedNow
	if now == nil {
		now = time.Now
	}
	return &HTTPClient{origin: u, now: now, client: &http.Client{Transport: transport, Timeout: cfg.Timeout,
		CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }}}, nil
}

func (c *HTTPClient) exchange(ctx context.Context, method, path string, token Session, body io.Reader,
	consume func(*http.Response) error) error {
	if c == nil || c.origin == nil || c.client == nil || ctx == nil || !strings.HasPrefix(path, "/") || len(path) > 240 ||
		strings.ContainsAny(path, "\\%?#") || strings.Contains(path, "//") {
		return failure(StageAuthenticate, CodeInvalidInput, nil)
	}
	for _, part := range strings.Split(path[1:], "/") {
		if part == "" || part == "." || part == ".." {
			return failure(StageAuthenticate, CodeInvalidInput, nil)
		}
		for _, ch := range part {
			if !(ch >= 'a' && ch <= 'z' || ch >= '0' && ch <= '9' || ch == '-' || ch == '.' || ch == '_') {
				return failure(StageAuthenticate, CodeInvalidInput, nil)
			}
		}
	}
	u := *c.origin
	u.Path = path
	reqCtx, cancel := context.WithTimeout(ctx, c.client.Timeout)
	defer cancel()
	req, err := http.NewRequestWithContext(reqCtx, method, u.String(), body)
	if err != nil {
		return failure(StageAuthenticate, CodeInvalidInput, err)
	}
	req.Header.Set("Accept-Encoding", "identity")
	if body != nil {
		req.Header.Set("Content-Type", "application/json")
	}
	if len(token) != 0 {
		req.Header.Set("Authorization", "Bearer "+string(token))
	}
	resp, err := c.client.Do(req)
	if err != nil {
		if reqCtx.Err() != nil {
			return classify(StageAuthenticate, reqCtx.Err())
		}
		// Discard the raw transport/TLS error: it can echo request or endpoint
		// text and must never be retained as an unwrap-able cause.
		var certErr *tls.CertificateVerificationError
		if errors.As(err, &certErr) {
			return failure(StageAuthenticate, CodeTLSIdentity, nil)
		}
		return failure(StageAuthenticate, CodeNetwork, nil)
	}
	defer resp.Body.Close()
	if resp.StatusCode >= 300 && resp.StatusCode < 400 {
		return failure(StageAuthenticate, CodeRedirectRefused, nil)
	}
	enc := resp.Header.Values("Content-Encoding")
	if len(resp.TransferEncoding) != 0 || len(enc) > 1 || len(enc) == 1 && !strings.EqualFold(enc[0], "identity") {
		return failure(StageAuthenticate, CodeProtocolViolation, nil)
	}
	if err := consume(resp); err != nil {
		if reqCtx.Err() != nil {
			return classify(StageAuthenticate, reqCtx.Err())
		}
		return err
	}
	if reqCtx.Err() != nil {
		return classify(StageAuthenticate, reqCtx.Err())
	}
	return nil
}

func (c *HTTPClient) CloseIdleConnections() {
	if c != nil && c.client != nil {
		c.client.CloseIdleConnections()
	}
}

func readBody(resp *http.Response, limit int64) ([]byte, error) {
	if resp.ContentLength > limit {
		return nil, failure(StageAuthenticate, CodeResponseTooLarge, nil)
	}
	data, err := io.ReadAll(io.LimitReader(resp.Body, limit+1))
	if err != nil || resp.ContentLength >= 0 && int64(len(data)) != resp.ContentLength {
		wipe(data)
		return nil, failure(StageAuthenticate, CodeTruncated, err)
	}
	if int64(len(data)) > limit {
		wipe(data)
		return nil, failure(StageAuthenticate, CodeResponseTooLarge, nil)
	}
	return data, nil
}
