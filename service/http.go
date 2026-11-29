package service

import (
	"bytes"
	"context"
	"crypto/rand"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"io"
	"net"
	"net/http"
	"os"
	"regexp"
	"strconv"
	"strings"
	"sync"
	"time"
	"unicode/utf8"
)

const (
	maxLine     = 256
	maxHeaders  = 16 * 1024
	maxFields   = 64
	maxBody     = 16 * 1024
	maxMetadata = 1 << 20
	maxTarget   = 128 << 20
)

var metadataName = regexp.MustCompile(`^(timestamp\.json|[1-9][0-9]{0,9}\.(root|snapshot|targets|stable|beta|dev)\.json)$`)
var targetName = regexp.MustCompile(`^[0-9a-f]{64}\.[a-z0-9][a-z0-9.-]{0,95}$`)

type requestIDKey struct{}

func requestIDFromContext(ctx context.Context) string {
	v, _ := ctx.Value(requestIDKey{}).(string)
	return v
}

type ServerConfig struct {
	Readiness                                       Readiness
	RequestTimeout                                  time.Duration
	LoginIngress, ProtectedIngress, DeliveryIngress *Admission
}
type Server struct {
	Identity  *IdentityService
	Admin     AdminCommands
	Repo      Repository
	Inventory Inventory
	Config    ServerConfig
	initOnce  sync.Once
}

func (s *Server) init() {
	s.initOnce.Do(func() {
		if s.Config.LoginIngress == nil {
			s.Config.LoginIngress = NewAdmission(AdmissionConfig{PerAlias: 80, PerAccount: 80, PerSource: 120, Shared: 1000, MaxBuckets: 8192}, nil)
		}
		if s.Config.ProtectedIngress == nil {
			s.Config.ProtectedIngress = NewAdmission(AdmissionConfig{PerAlias: 240, PerAccount: 240, PerSource: 400, Shared: 4000, MaxBuckets: 8192}, nil)
		}
		if s.Config.DeliveryIngress == nil {
			s.Config.DeliveryIngress = NewAdmission(AdmissionConfig{PerAlias: 4, PerAccount: 4, PerSource: 4, Shared: 16, MaxBuckets: 8192}, nil)
		}
	})
}
func (s *Server) Handler() http.Handler { s.init(); return http.HandlerFunc(s.serve) }
func (s *Server) HTTPServer(address string) *http.Server {
	timeout := s.Config.RequestTimeout
	if timeout <= 0 {
		timeout = 15 * time.Second
	}
	return &http.Server{Addr: address, Handler: s.Handler(), ReadHeaderTimeout: 5 * time.Second, ReadTimeout: timeout, WriteTimeout: 30 * time.Second, IdleTimeout: 60 * time.Second, MaxHeaderBytes: maxHeaders}
}
func (s *Server) InternalHandler() http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		common(w)
		w.Header().Set("X-Request-ID", requestID())
		if r.Method != http.MethodGet {
			fail(w, 405, "method_not_allowed", 0)
			return
		}
		if r.URL.Path == "/livez" {
			w.WriteHeader(200)
			return
		}
		if r.URL.Path == "/readyz" {
			if s.Config.Readiness == nil || s.Config.Readiness.Ready(r.Context()) {
				w.WriteHeader(200)
			} else {
				fail(w, 503, "not_ready", 1)
			}
			return
		}
		fail(w, 404, "not_found", 0)
	})
}
func (s *Server) InternalHTTPServer(address string) *http.Server {
	return &http.Server{Addr: address, Handler: s.InternalHandler(), ReadHeaderTimeout: 2 * time.Second, ReadTimeout: 3 * time.Second, WriteTimeout: 3 * time.Second, MaxHeaderBytes: 2048}
}
func (s *Server) serve(w http.ResponseWriter, r *http.Request) {
	tracked := &statusWriter{ResponseWriter: w}
	w = tracked
	common(w)
	id := requestID()
	w.Header().Set("X-Request-ID", id)
	r = r.WithContext(context.WithValue(r.Context(), requestIDKey{}, id))
	defer func() {
		if s.Repo != nil {
			status := tracked.status
			if status == 0 {
				status = 200
			}
			_ = s.Repo.AuditEvent(r.Context(), "service", "http.request", "status", routeLabel(r)+":"+strconv.Itoa(status))
		}
	}()
	if !withinLimits(r) {
		fail(w, 431, "headers_too_large", 0)
		return
	}
	if r.URL.RawQuery != "" || !canonical(r.RequestURI) {
		fail(w, 400, "invalid_request", 0)
		return
	}
	if r.Header.Get("Range") != "" || r.Header.Get("Content-Encoding") != "" || len(r.TransferEncoding) > 0 {
		fail(w, 400, "invalid_request", 0)
		return
	}
	lane := s.Config.ProtectedIngress
	if strings.HasPrefix(r.URL.Path, "/v1/releases/") {
		lane = s.Config.DeliveryIngress
	}
	if r.URL.Path == "/v2/sessions/discord" || r.URL.Path == "/v2/device/challenges" {
		lane = s.Config.LoginIngress
	}
	host, _, e := net.SplitHostPort(r.RemoteAddr)
	if e != nil {
		host = r.RemoteAddr
	}
	if len(host) > 128 {
		host = host[:128]
	}
	if res, ok := lane.Reserve("ingress", "ingress", host); !ok {
		fail(w, 429, "rate_limited", 1)
		return
	} else {
		res.Start()
	}
	switch {
	case r.URL.Path == "/v2/device/challenges" && r.Method == http.MethodPost:
		s.challenge(w, r)
	case r.URL.Path == "/v2/sessions/discord" && r.Method == http.MethodPost:
		s.login(w, r)
	case r.URL.Path == "/v2/sessions/refresh" && r.Method == http.MethodPost:
		s.refresh(w, r)
	case r.URL.Path == "/v2/sessions/current" && r.Method == http.MethodDelete:
		s.revoke(w, r)
	case strings.HasPrefix(r.URL.Path, "/v2/startup/check/") && r.Method == http.MethodGet:
		s.startupCheck(w, r)
	case strings.HasPrefix(r.URL.Path, "/v1/releases/metadata/") && r.Method == http.MethodGet:
		s.metadata(w, r)
	case strings.HasPrefix(r.URL.Path, "/v1/releases/targets/") && r.Method == http.MethodGet:
		s.target(w, r)
	case strings.HasPrefix(r.URL.Path, "/v2/admin/accounts/"):
		s.admin(w, r)
	case r.Method != http.MethodGet && r.Method != http.MethodPost && r.Method != http.MethodDelete:
		fail(w, 405, "method_not_allowed", 0)
	default:
		fail(w, 404, "not_found", 0)
	}
}
func (s *Server) challenge(w http.ResponseWriter, r *http.Request) {
	if !emptyBody(r) {
		fail(w, 400, "invalid_request", 0)
		return
	}
	c, e := s.Identity.IssueChallenge(r.Context())
	if e != nil {
		fromErr(w, e)
		return
	}
	writeJSON(w, 201, map[string]any{"challengeId": c.ID, "challenge": base64.RawURLEncoding.EncodeToString(c.Nonce), "state": c.State, "expiresAt": c.ExpiresAt.UTC()})
}
func (s *Server) login(w http.ResponseWriter, r *http.Request) {
	var in struct {
		Code        string `json:"authorizationCode"`
		Verifier    string `json:"pkceVerifier"`
		ChallengeID string `json:"challengeId"`
		State       string `json:"state"`
		PublicKey   string `json:"devicePublicKey"`
		Proof       string `json:"deviceProof"`
		HWID        string `json:"hwidSignal"`
		Remember    bool   `json:"remember"`
	}
	if !decodeBody(w, r, &in) {
		return
	}
	out, e := s.Identity.Login(r.Context(), LoginRequest{Code: in.Code, Verifier: in.Verifier, ChallengeID: in.ChallengeID, State: in.State, PublicKey: in.PublicKey, Proof: in.Proof, HWIDSignal: in.HWID, Remember: in.Remember, Source: clientSource(r)})
	if e != nil {
		fromErr(w, e)
		return
	}
	writeJSON(w, 201, out)
}
func (s *Server) refresh(w http.ResponseWriter, r *http.Request) {
	var in struct {
		Token       string `json:"refreshToken"`
		ChallengeID string `json:"challengeId"`
		State       string `json:"state"`
		Proof       string `json:"deviceProof"`
	}
	if !decodeBody(w, r, &in) {
		return
	}
	out, e := s.Identity.RefreshSession(r.Context(), in.Token, in.ChallengeID, in.State, in.Proof)
	if e != nil {
		fromErr(w, e)
		return
	}
	writeJSON(w, 200, out)
}
func (s *Server) revoke(w http.ResponseWriter, r *http.Request) {
	_, _, _, token, e := s.authorize(r)
	if e != nil {
		fromErr(w, e)
		return
	}
	raw, _ := base64.RawURLEncoding.DecodeString(token)
	d := sha256.Sum256(raw)
	if e = s.Repo.RevokeSession(r.Context(), d[:]); e != nil {
		fromErr(w, e)
		return
	}
	w.WriteHeader(204)
}
func (s *Server) startupCheck(w http.ResponseWriter, r *http.Request) {
	name := strings.TrimPrefix(r.URL.Path, "/v2/startup/check/")
	channel, ok := ParseChannel(name)
	if !ok || strings.Contains(name, "/") {
		fail(w, 404, "not_found", 0)
		return
	}
	a, d, _, _, e := s.authorizeChannel(r, &channel)
	if e != nil {
		fromErr(w, e)
		return
	}
	writeJSON(w, 200, map[string]any{"account": a.DiscordID, "device": d.ID, "channel": channel, "authorized": true})
}
func (s *Server) metadata(w http.ResponseWriter, r *http.Request) {
	key := strings.TrimPrefix(r.URL.Path, "/v1/releases/metadata/")
	if !metadataName.MatchString(key) {
		fail(w, 404, "not_found", 0)
		return
	}
	var channel *Channel
	for _, c := range []Channel{Stable, Beta, Dev} {
		if strings.HasSuffix(key, "."+string(c)+".json") {
			channel = &c
		}
	}
	if _, _, _, _, e := s.authorizeChannel(r, channel); e != nil {
		fromErr(w, e)
		return
	}
	if s.Inventory == nil {
		fail(w, 503, "not_ready", 1)
		return
	}
	b, e := s.Inventory.Metadata(r.Context(), key)
	if e != nil {
		fromErr(w, e)
		return
	}
	writeBlob(w, b, maxMetadata, "application/json", func() error {
		_, _, _, _, err := s.authorizeChannel(r, channel)
		return err
	})
}
func (s *Server) target(w http.ResponseWriter, r *http.Request) {
	key := strings.TrimPrefix(r.URL.Path, "/v1/releases/targets/")
	if !targetName.MatchString(key) {
		fail(w, 404, "not_found", 0)
		return
	}
	if s.Inventory == nil {
		fail(w, 503, "not_ready", 1)
		return
	}
	b, c, e := s.Inventory.Target(r.Context(), key)
	if e != nil {
		fromErr(w, e)
		return
	}
	if _, _, _, _, e = s.authorizeChannel(r, &c); e != nil {
		fromErr(w, e)
		return
	}
	if b.SHA256 != strings.SplitN(key, ".", 2)[0] {
		fail(w, 503, "not_ready", 1)
		return
	}
	writeBlob(w, b, maxTarget, "application/octet-stream", func() error {
		_, _, _, _, err := s.authorizeChannel(r, &c)
		return err
	})
}
func (s *Server) admin(w http.ResponseWriter, r *http.Request) {
	if s.Admin == nil {
		fail(w, 404, "not_found", 0)
		return
	}
	parts := strings.Split(strings.TrimPrefix(r.URL.Path, "/v2/admin/accounts/"), "/")
	if len(parts) < 2 || parts[0] == "" {
		fail(w, 404, "not_found", 0)
		return
	}
	token, e := bearer(r)
	if e != nil {
		fromErr(w, e)
		return
	}
	var in struct {
		Reason string `json:"reason"`
	}
	switch {
	case len(parts) == 2 && parts[1] == "devices" && r.Method == http.MethodGet:
		list, e := s.Admin.List(r.Context(), token, parts[0])
		if e != nil {
			fromErr(w, e)
			return
		}
		writeJSON(w, 200, map[string]any{"devices": list})
	case len(parts) == 3 && parts[1] == "devices" && (parts[2] == "hwid-reset" || parts[2] == "revoke") && r.Method == http.MethodPost:
		if !decodeBody(w, r, &in) {
			return
		}
		if parts[2] == "hwid-reset" {
			e = s.Admin.ResetDeviceHWID(r.Context(), token, parts[0], in.Reason)
		} else {
			e = s.Admin.RevokeAccountDevice(r.Context(), token, parts[0], in.Reason)
		}
		if e != nil {
			fromErr(w, e)
			return
		}
		w.WriteHeader(204)
	case len(parts) == 2 && parts[1] == "disable" && r.Method == http.MethodPost:
		if !decodeBody(w, r, &in) {
			return
		}
		if e = s.Admin.DisableAccount(r.Context(), token, parts[0], in.Reason); e != nil {
			fromErr(w, e)
			return
		}
		w.WriteHeader(204)
	default:
		fail(w, 404, "not_found", 0)
	}
}
func (s *Server) authorize(r *http.Request) (Account, Device, []Channel, string, error) {
	token, e := bearer(r)
	if e != nil {
		return Account{}, Device{}, nil, "", e
	}
	a, d, c, e := s.Identity.Authorize(r.Context(), token, nil)
	return a, d, c, token, e
}
func (s *Server) authorizeChannel(r *http.Request, c *Channel) (Account, Device, []Channel, string, error) {
	token, e := bearer(r)
	if e != nil {
		return Account{}, Device{}, nil, "", e
	}
	a, d, channels, e := s.Identity.Authorize(r.Context(), token, c)
	return a, d, channels, token, e
}
func bearer(r *http.Request) (string, error) {
	v := r.Header.Values("Authorization")
	if len(v) != 1 || strings.Contains(v[0], ",") {
		return "", ErrInvalid
	}
	if !strings.HasPrefix(v[0], "Bearer ") {
		return "", ErrUnauth
	}
	return strings.TrimPrefix(v[0], "Bearer "), nil
}
func common(w http.ResponseWriter) {
	w.Header().Set("Cache-Control", "no-store")
	w.Header().Set("X-Content-Type-Options", "nosniff")
}
func withinLimits(r *http.Request) bool {
	line := len(r.Method) + 1 + len(r.RequestURI) + 1 + len(r.Proto) + 2
	if line > maxLine {
		return false
	}
	size := line + 2
	fields := 0
	for k, vs := range r.Header {
		fields += len(vs)
		for _, v := range vs {
			size += len(k) + 2 + len(v) + 2
		}
	}
	return fields <= maxFields && size <= maxHeaders
}
func canonical(s string) bool {
	if s == "" || s[0] != '/' || strings.ContainsAny(s, "%\\\x00") || strings.Contains(s, "//") {
		return false
	}
	for _, p := range strings.Split(s, "/") {
		if p == "." || p == ".." {
			return false
		}
		for _, c := range p {
			if c > 127 {
				return false
			}
		}
	}
	return true
}
func clientSource(r *http.Request) string {
	host, _, e := net.SplitHostPort(r.RemoteAddr)
	if e != nil {
		host = r.RemoteAddr
	}
	if len(host) > 128 {
		host = host[:128]
	}
	return host
}
func emptyBody(r *http.Request) bool {
	b, e := io.ReadAll(io.LimitReader(r.Body, 1))
	return e == nil && len(b) == 0
}
func decodeBody(w http.ResponseWriter, r *http.Request, v any) bool {
	if !strings.EqualFold(strings.SplitN(r.Header.Get("Content-Type"), ";", 2)[0], "application/json") {
		fail(w, 415, "unsupported_media_type", 0)
		return false
	}
	b, e := io.ReadAll(http.MaxBytesReader(w, r.Body, maxBody))
	if e != nil {
		fail(w, 413, "request_too_large", 0)
		return false
	}
	defer clear(b)
	if !json.Valid(b) || !utf8.Valid(b) || len(b) >= 3 && bytes.Equal(b[:3], []byte{0xef, 0xbb, 0xbf}) || !uniqueJSON(b) {
		fail(w, 400, "invalid_request", 0)
		return false
	}
	d := json.NewDecoder(bytes.NewReader(b))
	d.DisallowUnknownFields()
	if d.Decode(v) != nil {
		fail(w, 400, "invalid_request", 0)
		return false
	}
	var extra any
	if d.Decode(&extra) != io.EOF {
		fail(w, 400, "invalid_request", 0)
		return false
	}
	return true
}
func writeJSON(w http.ResponseWriter, status int, v any) {
	b, e := json.Marshal(v)
	if e != nil || len(b) > 4096 {
		fail(w, 500, "internal_error", 0)
		return
	}
	defer clear(b)
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_, _ = w.Write(b)
}
func writeBlob(w http.ResponseWriter, b InventoryBlob, max int64, contentType string, reauthorize func() error) {
	if b.Size < 0 || b.Size > max || b.Open == nil || len(b.SHA256) != 64 {
		fail(w, 503, "not_ready", 1)
		return
	}
	rd, e := b.Open()
	if e != nil {
		fail(w, 503, "not_ready", 1)
		return
	}
	defer rd.Close()
	spool, e := os.CreateTemp("", "motchi-delivery-*")
	if e != nil {
		fail(w, 503, "not_ready", 1)
		return
	}
	name := spool.Name()
	defer func() { _ = spool.Close(); _ = os.Remove(name) }()
	h := sha256.New()
	written, e := io.CopyN(io.MultiWriter(spool, h), rd, b.Size)
	if e != nil || written != b.Size {
		fail(w, 503, "not_ready", 1)
		return
	}
	var extra [1]byte
	if n, readErr := io.ReadFull(rd, extra[:]); n != 0 || readErr != io.EOF || hex.EncodeToString(h.Sum(nil)) != b.SHA256 {
		fail(w, 503, "not_ready", 1)
		return
	}
	if _, e = spool.Seek(0, io.SeekStart); e != nil {
		fail(w, 503, "not_ready", 1)
		return
	}
	if reauthorize != nil {
		if e = reauthorize(); e != nil {
			fromErr(w, e)
			return
		}
	}
	w.Header().Set("Content-Type", contentType)
	w.Header().Set("Content-Length", strconv.FormatInt(b.Size, 10))
	w.WriteHeader(200)
	_, _ = io.CopyN(w, spool, b.Size)
}
func fromErr(w http.ResponseWriter, e error) {
	switch {
	case errors.Is(e, ErrInvalid):
		fail(w, 400, "invalid_request", 0)
	case errors.Is(e, ErrUnauth):
		w.Header().Set("WWW-Authenticate", "Bearer")
		fail(w, 401, "unauthenticated", 0)
	case errors.Is(e, ErrForbidden), errors.Is(e, ErrConflict):
		fail(w, 403, "forbidden", 0)
	case errors.Is(e, ErrNotFound):
		fail(w, 404, "not_found", 0)
	case errors.Is(e, ErrCapacity):
		fail(w, 429, "rate_limited", 1)
	default:
		fail(w, 503, "not_ready", 1)
	}
}
func fail(w http.ResponseWriter, status int, code string, retry int) {
	if retry > 0 {
		w.Header().Set("Retry-After", strconv.Itoa(retry))
	}
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	id := w.Header().Get("X-Request-ID")
	b, _ := json.Marshal(map[string]string{"error": code, "requestId": id})
	w.WriteHeader(status)
	_, _ = w.Write(b)
}
func requestID() string {
	var id [16]byte
	if _, e := rand.Read(id[:]); e != nil {
		return strings.Repeat("0", 32)
	}
	return hex.EncodeToString(id[:])
}

type statusWriter struct {
	http.ResponseWriter
	status int
}

func (w *statusWriter) WriteHeader(s int) {
	if w.status == 0 {
		w.status = s
		w.ResponseWriter.WriteHeader(s)
	}
}
func (w *statusWriter) Write(b []byte) (int, error) {
	if w.status == 0 {
		w.WriteHeader(200)
	}
	return w.ResponseWriter.Write(b)
}
func routeLabel(r *http.Request) string {
	switch {
	case r.URL.Path == "/v2/sessions/discord":
		return "discord_login"
	case r.URL.Path == "/v2/sessions/refresh":
		return "session_refresh"
	case strings.HasPrefix(r.URL.Path, "/v1/releases/metadata/"):
		return "release_metadata"
	case strings.HasPrefix(r.URL.Path, "/v1/releases/targets/"):
		return "release_target"
	case strings.HasPrefix(r.URL.Path, "/v2/admin/"):
		return "admin"
	default:
		return "other"
	}
}
func uniqueJSON(b []byte) bool {
	d := json.NewDecoder(bytes.NewReader(b))
	d.UseNumber()
	if !scanJSON(d, 0) {
		return false
	}
	_, e := d.Token()
	return e == io.EOF
}
func scanJSON(d *json.Decoder, depth int) bool {
	if depth > 12 {
		return false
	}
	t, e := d.Token()
	if e != nil {
		return false
	}
	delim, ok := t.(json.Delim)
	if !ok {
		return true
	}
	switch delim {
	case '{':
		seen := map[string]bool{}
		for d.More() {
			k, e := d.Token()
			if e != nil {
				return false
			}
			key, ok := k.(string)
			if !ok || seen[key] {
				return false
			}
			seen[key] = true
			if !scanJSON(d, depth+1) {
				return false
			}
		}
		t, e = d.Token()
		return e == nil && t == json.Delim('}')
	case '[':
		for d.More() {
			if !scanJSON(d, depth+1) {
				return false
			}
		}
		t, e = d.Token()
		return e == nil && t == json.Delim(']')
	default:
		return false
	}
}
