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
	"log"
	"net"
	"net/http"
	"os"
	"reflect"
	"regexp"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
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

// RequestIDFromContext returns the server-generated correlation ID, if any.
func RequestIDFromContext(ctx context.Context) string {
	v, _ := ctx.Value(requestIDKey{}).(string)
	return v
}

type ServerConfig struct {
	ListenerMode PublicListenerMode
	// RequireProxySource admits requests only from the pinned loopback mTLS
	// ingress. It is mandatory for the durable CT600 QA composition.
	RequireProxySource    bool
	ProxyClientCertSHA256 [32]byte
	// V2BindingKey is independently provisioned for the V2 environment.
	// It is immutable for the lifetime of the environment's stored bindings.
	V2BindingKey   []byte
	Readiness      Readiness
	RequestTimeout time.Duration
	SpoolDirectory string
	// QAStreamBoundInventory bypasses per-request spooling only for verified
	// immutable snapshots. Keep false until independent qualification.
	QAStreamBoundInventory bool
	// V2QA is the explicit QA fixture wiring for a non-durable in-memory V2
	// repository. It is honored only when the composed repository is not
	// durable and the configuration also acknowledges MOTCHI_V2_QA_REPOSITORY=1
	// under MOTCHI_ENV=development. The public production handler must never set
	// it, so a non-durable repository cannot serve V2 there.
	V2QA                                               bool
	LoginIngress, ProtectedIngress, DeliveryIngress    *Admission
	BearerMissIngress                                  *Admission
	LoginInFlight, ProtectedInFlight, DeliveryInFlight int
	// Telemetry receives bounded, best-effort events. Keep it open while serving.
	Telemetry chan<- RequestEvent
}

// PublicListenerMode is required for the public entry point. An unset mode is
// a composition error and fails closed before dispatching any route.
type PublicListenerMode uint8

const (
	PublicListenerUnset PublicListenerMode = iota
	PublicListenerV1
	PublicListenerV2
)

// TelemetryDrops counts events lost to an absent or full telemetry sink.
func (s *Server) TelemetryDrops() uint64 { return s.telemetryDrops.Load() }

type RequestEvent struct {
	RequestID string
	Route     string
	Status    int
}
type Server struct {
	Identity                           *IdentityService
	DiscordV2                          *DiscordV2
	Admin                              AdminCommands
	Repo                               Repository
	Inventory                          Inventory
	SupportVerifier                    SupportDecisionVerifier
	Config                             ServerConfig
	initOnce                           sync.Once
	telemetryDrops                     atomic.Uint64
	protectedSlots                     chan struct{}
	authLane, lookupLane, deliveryLane *ConcurrencyLane
	browserLane, protectedLane         *ConcurrencyLane
	browserIngress                     *Admission
	// V1LoginFixture is only consulted by FixtureHandler for synthetic V1
	// consumer tests. Production identity is Discord.
	V1LoginFixture V1LoginFixture
}

func (s *Server) init() {
	s.initOnce.Do(func() {
		s.Config.V2BindingKey = bytes.Clone(s.Config.V2BindingKey)
		if s.Config.LoginIngress == nil {
			s.Config.LoginIngress = NewAdmission(AdmissionConfig{PerAlias: 80, PerAccount: 80, PerSource: 12, Shared: 120, MaxBuckets: 8192}, nil)
		}
		if s.Config.ProtectedIngress == nil {
			s.Config.ProtectedIngress = NewAdmission(AdmissionConfig{PerAlias: 240, PerAccount: 240, PerSource: 400, Shared: 4000, MaxBuckets: 8192}, nil)
		}
		if s.Config.DeliveryIngress == nil {
			s.Config.DeliveryIngress = NewAdmission(AdmissionConfig{PerAccount: 32, PerDevice: 32, PerSource: 96, Shared: 512, MaxBuckets: 8192}, nil)
		}
		if s.Config.BearerMissIngress == nil {
			s.Config.BearerMissIngress = NewAdmission(AdmissionConfig{PerSource: 96, Shared: 512, MaxBuckets: 8192}, nil)
		}
		s.protectedSlots = slots(s.Config.ProtectedInFlight, 16)
		s.protectedLane = NewConcurrencyLane(LaneCaps{Shared: min(16, cap(s.protectedSlots)), Source: 2, Account: 2})
		authShared := s.Config.LoginInFlight
		if authShared <= 0 {
			authShared = 8
		}
		deliveryShared := s.Config.DeliveryInFlight
		if deliveryShared <= 0 {
			deliveryShared = 8
		}
		s.authLane = NewConcurrencyLane(LaneCaps{Shared: min(8, authShared), Source: 2, Account: 1})
		s.lookupLane = NewConcurrencyLane(LaneCaps{Shared: 8, Source: 2})
		s.deliveryLane = NewConcurrencyLane(LaneCaps{Shared: min(8, deliveryShared), Source: 2, Account: 2})
		s.browserLane = NewConcurrencyLane(LaneCaps{Shared: 4, Source: 1, Account: 1})
		s.browserIngress = NewAdmission(AdmissionConfig{PerSource: 12, Shared: 120, MaxBuckets: 120}, nil)
		if s.Config.RequestTimeout <= 0 {
			s.Config.RequestTimeout = 15 * time.Second
		}
	})
}
func slots(limit, fallback int) chan struct{} {
	if limit <= 0 {
		limit = fallback
	}
	return make(chan struct{}, limit)
}

// Handler is the public production listener. It serves V2 routes only for a
// durable V2 repository and never honors the QA wiring (ServerConfig.V2QA), so
// a non-durable repository fails closed regardless of environment or flags.
func (s *Server) Handler() http.Handler { return s.handler(false, false) }

// FixtureHandler is the isolated V1 fixture listener. It serves the synthetic
// V1 login fixture and never serves V2 routes.
func (s *Server) FixtureHandler() http.Handler { return s.handler(true, false) }

// QAHandler is the isolated QA wiring for a non-durable in-memory V2
// repository. It is the only surface that honors ServerConfig.V2QA, which is
// itself honored only together with MOTCHI_ENV=development and
// MOTCHI_V2_QA_REPOSITORY=1.
func (s *Server) QAHandler() http.Handler { return s.handler(false, s.Config.V2QA) }

func (s *Server) handler(fixture, qa bool) http.Handler {
	s.init()
	var handler http.Handler = http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { s.serve(w, r, fixture, qa) })
	if s.Config.RequireProxySource {
		handler = requireAuthenticatedProxySource(s.Config.ProxyClientCertSHA256, handler)
	}
	return handler
}
func (s *Server) HTTPServer(address string) *http.Server {
	handler := s.Handler()
	server := &http.Server{Addr: address, Handler: handler, ReadHeaderTimeout: 5 * time.Second, ReadTimeout: s.Config.RequestTimeout, WriteTimeout: s.Config.RequestTimeout, IdleTimeout: 60 * time.Second, MaxHeaderBytes: maxHeaders}
	if s.DiscordV2 != nil {
		// net/http's exceptional diagnostics are free-form and may include client bytes.
		server.ErrorLog = log.New(io.Discard, "", 0)
	}
	return server
}
func (s *Server) InternalHandler() http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		common(w)
		w.Header().Set("X-Request-ID", requestID())
		if r.Method != http.MethodGet {
			w.Header().Set("Allow", http.MethodGet)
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
func (s *Server) serve(w http.ResponseWriter, r *http.Request, fixture, qa bool) {
	path := r.URL.Path
	if !fixture && !qa && s.Config.ListenerMode != PublicListenerV1 && s.Config.ListenerMode != PublicListenerV2 {
		fail(w, 503, "not_ready", 1)
		return
	}
	if !fixture && !qa && s.Config.ListenerMode == PublicListenerV2 &&
		(s.DiscordV2 == nil || !s.DiscordV2.RepositoryAuthorized(false)) {
		fail(w, 503, "not_ready", 1)
		return
	}
	if !fixture && !qa && s.Config.ListenerMode == PublicListenerV1 && s.DiscordV2 != nil {
		fail(w, 503, "not_ready", 1)
		return
	}
	v2 := s.DiscordV2 != nil && !fixture && s.DiscordV2.RepositoryAuthorized(qa)
	browser := v2 && browserPath(path)
	interactive := v2 && v2AuthPath(path)
	lineOK := withinLimits(r)
	var callbackQuery string
	var hasCallbackQuery bool
	if browser {
		w.Header().Set("Referrer-Policy", "no-referrer")
		r, callbackQuery, hasCallbackQuery = stripCallbackQuery(r)
	}
	tracked := &statusWriter{ResponseWriter: w}
	w = tracked
	common(w)
	id := requestID()
	w.Header().Set("X-Request-ID", id)
	defer func() {
		select {
		case s.Config.Telemetry <- RequestEvent{RequestID: id, Route: routeLabel(r), Status: tracked.status}:
		default:
			s.telemetryDrops.Add(1)
		}
	}()
	if !lineOK {
		fail(w, 431, "headers_too_large", 0)
		return
	}
	if r.URL.ForceQuery || r.URL.RawQuery != "" || !canonical(r.RequestURI) {
		fail(w, 400, "invalid_request", 0)
		return
	}
	if v2 && (r.Host != strings.TrimPrefix(s.DiscordV2.provider.config.PublicURL, "https://") ||
		r.TLS == nil || r.URL.RawPath != "" || r.RequestURI != path || strings.ContainsRune(path, '?') || strings.HasSuffix(path, "/") && path != "/" ||
		len(r.Header.Values("Host")) != 0 || len(r.Header.Values("Proxy-Authorization")) != 0) {
		fail(w, 400, "invalid_request", 0)
		return
	}
	if len(r.Header.Values("Range")) != 0 || len(r.TransferEncoding) > 0 || !v2 && len(r.Header.Values("Content-Encoding")) != 0 {
		fail(w, 400, "invalid_request", 0)
		return
	}
	if !fixture && s.DiscordV2 != nil && !v2 {
		// A configured V2 composition that is not authorized fences the whole
		// origin: no legacy V1 route (including V1 release authorization) may
		// fall through to the legacy identity system.
		fail(w, 404, "not_found", 0)
		return
	}
	method := routeMethod(path, fixture)
	if v2 {
		method = publicV2Method(path)
	} else if (s.DiscordV2 != nil || !fixture) && strings.HasPrefix(path, "/v2/") {
		method = ""
	}
	if method == "" {
		fail(w, 404, "not_found", 0)
		return
	}
	if r.Method != method && !(path == discordStart && (r.Method == http.MethodGet || r.Method == http.MethodPost)) {
		w.Header().Set("Allow", method)
		fail(w, 405, "method_not_allowed", 0)
		return
	}
	if v2 {
		auth := r.Header.Values("Authorization")
		if len(auth) > 1 || len(auth) == 1 && strings.Contains(auth[0], ",") {
			fail(w, 400, "invalid_request", 0)
			return
		}
		if !browser && !interactive && strings.HasPrefix(path, "/v2/") && r.Method == http.MethodPost &&
			(!exactMediaType(r, "application/json") || len(r.Header.Values("Content-Encoding")) != 0) {
			fail(w, 415, "unsupported_media_type", 0)
			return
		}
	}
	if v2 && !browser && !interactive && len(r.Header.Values("Content-Encoding")) != 0 {
		fail(w, 400, "invalid_request", 0)
		return
	}
	timeout := s.Config.RequestTimeout
	if v2 {
		timeout = min(timeout, 15*time.Second)
	}
	ctx, cancel := context.WithTimeout(context.WithValue(r.Context(), requestIDKey{}, id), timeout)
	defer cancel()
	r = r.WithContext(ctx)
	controller := http.NewResponseController(w)
	deadline, _ := ctx.Deadline()
	_ = controller.SetReadDeadline(deadline)
	_ = controller.SetWriteDeadline(deadline)
	if v2 {
		s.publicV2(w, r, callbackQuery, hasCallbackQuery)
		return
	}
	lane := s.Config.ProtectedIngress
	work := s.protectedSlots
	delivery := isDeliveryPath(path)
	if delivery {
		lane = s.Config.DeliveryIngress
	}
	switch path {
	case "/v1/sessions", "/v2/sessions/discord", "/v2/device/challenges", "/v2/sessions/refresh":
		lane = s.Config.LoginIngress
	}
	metered := path == "/v2/me" || strings.HasPrefix(path, "/v1/releases/")
	authRequest := path == "/v1/sessions" || path == "/v2/sessions/discord" || path == "/v2/device/challenges" || path == "/v2/sessions/refresh"
	if !metered {
		if authRequest {
			if !s.authLane.Acquire(ctx, LaneRequest{ID: id + "-auth", Source: clientSource(r)}) {
				fail(w, 503, "not_ready", 1)
				return
			}
			defer s.authLane.ReleaseAndDispatch(id + "-auth")
		} else {
			select {
			case work <- struct{}{}:
				defer func() { <-work }()
			default:
				fail(w, 503, "not_ready", 1)
				return
			}
		}
		if res, ok := lane.reserve("", "", clientSource(r), true); !ok || !res.Start() {
			fail(w, 429, "rate_limited", 1)
			return
		}
	}
	switch {
	case path == "/v1/sessions":
		s.loginV1(w, r, fixture)
	case path == "/v1/me":
		s.me(w, r)
	case path == "/v2/me":
		s.meV2(w, r)
	case path == "/v2/device/challenges":
		s.challenge(w, r)
	case path == "/v2/sessions/discord":
		s.login(w, r)
	case path == "/v2/sessions/refresh":
		s.refresh(w, r)
	case path == "/v1/sessions/current" || path == "/v2/sessions/current":
		s.revoke(w, r)
	case strings.HasPrefix(path, "/v2/startup/check/"):
		s.startupCheck(w, r)
	case strings.HasPrefix(path, "/v1/releases/metadata/"):
		s.release(w, r, false, false)
	case strings.HasPrefix(path, "/v1/releases/targets/"):
		s.release(w, r, false, true)
	default:
		s.admin(w, r)
	}
}

func routeMethod(path string, fixture bool) string {
	switch {
	case path == "/v1/sessions":
		return http.MethodPost
	case path == "/v1/sessions/current":
		return http.MethodDelete
	case path == "/v1/me", path == "/v2/me", strings.HasPrefix(path, "/v1/releases/metadata/"), strings.HasPrefix(path, "/v1/releases/targets/"):
		return http.MethodGet
	case !fixture:
		return ""
	case path == "/v2/device/challenges", path == "/v2/sessions/discord", path == "/v2/sessions/refresh":
		return http.MethodPost
	case path == "/v2/sessions/current":
		return http.MethodDelete
	case strings.HasPrefix(path, "/v2/startup/check/"):
		return http.MethodGet
	}
	if path, ok := strings.CutPrefix(path, "/v2/admin/accounts/"); ok {
		_, action, found := strings.Cut(path, "/")
		if found {
			switch action {
			case "devices":
				return http.MethodGet
			case "devices/hwid-reset", "devices/revoke", "disable":
				return http.MethodPost
			}
		}
	}
	return ""
}

func isDeliveryPath(path string) bool {
	return path == "/v2/me" || strings.HasPrefix(path, "/v1/releases/metadata/") || strings.HasPrefix(path, "/v1/releases/targets/")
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

type V1LoginFixture interface {
	LoginV1(context.Context, string, string) (V1Session, error)
}

type V1Me struct {
	Account      string    `json:"account"`
	Entitlements []Channel `json:"entitlements"`
	ExpiresAt    time.Time `json:"expiresAt"`
}
type V2Me struct {
	Account      string    `json:"account"`
	Device       string    `json:"device"`
	Entitlements []Channel `json:"entitlements"`
	ExpiresAt    time.Time `json:"expiresAt"`
}
type V1Session struct {
	AccessToken string `json:"accessToken"`
	V1Me
}

var v1Alias = regexp.MustCompile(`^[a-z0-9][a-z0-9._-]{0,63}$`)

func (s *Server) loginV1(w http.ResponseWriter, r *http.Request, fixture bool) {
	var in struct {
		Username string `json:"username"`
		Password string `json:"password"`
	}
	if !decodeBody(w, r, &in) {
		return
	}
	if !v1Alias.MatchString(in.Username) || len(in.Password) == 0 || len(in.Password) > 1024 {
		fail(w, 400, "invalid_request", 0)
		return
	}
	if !fixture || s.V1LoginFixture == nil {
		fromErr(w, ErrUnavailable)
		return
	}
	out, err := s.V1LoginFixture.LoginV1(r.Context(), in.Username, in.Password)
	if errors.Is(err, ErrUnauth) {
		fail(w, 401, "invalid_credentials", 0)
		return
	}
	if err != nil {
		fromErr(w, err)
		return
	}
	out.ExpiresAt = out.ExpiresAt.UTC()
	writeJSON(w, 201, out)
}

func (s *Server) me(w http.ResponseWriter, r *http.Request) {
	token, e := bearer(r)
	if e != nil {
		fromErr(w, e)
		return
	}
	auth, e := s.Identity.authorize(r.Context(), token, nil, false)
	if e != nil {
		fromErr(w, e)
		return
	}
	writeJSON(w, 200, V1Me{Account: auth.account.DiscordID, Entitlements: auth.channels, ExpiresAt: auth.session.ExpiresAt.UTC()})
}
func (s *Server) meV2(w http.ResponseWriter, r *http.Request) {
	auth, _, release, e := s.admitDelivery(r)
	if e != nil {
		fromErr(w, e)
		return
	}
	defer release()
	writeJSON(w, 200, V2Me{Account: auth.account.DiscordID, Device: auth.device.ID, Entitlements: auth.channels, ExpiresAt: auth.session.ExpiresAt.UTC()})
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
		Remember    bool   `json:"remember,omitempty"`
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
	repo := s.Repo
	if repo == nil {
		repo = s.Identity.Repo
	}
	if e = repo.RevokeSession(r.Context(), d[:]); e != nil {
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
func (s *Server) release(w http.ResponseWriter, r *http.Request, v2, target bool) {
	ctx := r.Context()
	var channels []Channel
	var denyChannel func() error
	var finish func(InventorySnapshot, *Channel, func()) error
	if v2 {
		b, release, err := s.v2AdmitDelivery(r)
		if err != nil {
			v2ProtectedError(w, err)
			return
		}
		defer release()
		g, err := s.v2Authorize(ctx, b, nil, true)
		if err != nil {
			fromErr(w, err)
			return
		}
		channels = g.channels()
		denyChannel = func() error { return s.v2DeliveryDenial(ctx, b, ErrForbidden, "current_grant") }
		finish = func(snapshot InventorySnapshot, channel *Channel, commit func()) error {
			g, err := s.v2Authorize(ctx, b, channel, true)
			if err != nil {
				return err
			}
			err = snapshot.WithActive(ctx, func() error {
				return s.v2Guard(ctx, b, channel, true, g, func(v2Grant) error {
					// Recheck snapshot applicability inside the final guarded
					// callback, immediately before committing headers. The
					// repository guard may have blocked long enough for the
					// snapshot to expire at equality.
					if signed, ok := snapshot.(*signedSnapshot); ok && !signed.applicable(ctx) {
						return ErrUnavailable
					}
					commit()
					return nil
				})
			})
			return s.v2FinalError(ctx, b, err)
		}
	} else {
		auth, token, release, err := s.admitDelivery(r)
		if err != nil {
			fromErr(w, err)
			return
		}
		defer release()
		channels = auth.channels
		finish = func(snapshot InventorySnapshot, channel *Channel, commit func()) error {
			if _, err := s.Identity.authorizeKnown(ctx, token, auth, channel, false); err != nil {
				return err
			}
			return snapshot.WithActive(ctx, func() error {
				if _, err := s.Identity.localSession(ctx, token); err != nil {
					return err
				}
				if signed, ok := snapshot.(*signedSnapshot); ok && !signed.applicable(ctx) {
					return ErrUnavailable
				}
				commit()
				return nil
			})
		}
	}
	prefix, matcher, max, contentType := "/v1/releases/metadata/", metadataName, int64(maxMetadata), "application/json"
	if target {
		prefix, matcher, max, contentType = "/v1/releases/targets/", targetName, maxTarget, "application/octet-stream"
	}
	key := strings.TrimPrefix(r.URL.Path, prefix)
	if !matcher.MatchString(key) {
		fail(w, 404, "not_found", 0)
		return
	}
	snapshot, err := s.deliverySnapshot(ctx)
	if err != nil {
		fromErr(w, err)
		return
	}
	if _, signed := snapshot.(*signedSnapshot); v2 && !signed {
		fromErr(w, ErrUnavailable)
		return
	}
	var blob InventoryBlob
	var channel *Channel
	if target {
		b, c, err := snapshot.Target(ctx, key)
		if err != nil {
			fromErr(w, err)
			return
		}
		if !hasChannel(channels, c) {
			err := error(ErrForbidden)
			if denyChannel != nil {
				err = denyChannel()
			}
			fromErr(w, err)
			return
		}
		if b.SHA256 != strings.SplitN(key, ".", 2)[0] {
			fail(w, 503, "not_ready", 1)
			return
		}
		blob, channel = b, &c
	} else {
		blob, err = snapshot.Metadata(ctx, key)
		if err != nil {
			fromErr(w, err)
			return
		}
	}
	s.deliver(w, r, blob, max, contentType, v2, func(commit func()) error {
		return finish(snapshot, channel, commit)
	})
}

func (s *Server) admitDelivery(r *http.Request) (authorization, string, func(), error) {
	token, e := bearer(r)
	if e != nil {
		return authorization{}, "", func() {}, e
	}
	source := clientSource(r)
	id := RequestIDFromContext(r.Context())
	if !s.lookupLane.Acquire(r.Context(), LaneRequest{ID: id + "-lookup", Source: source}) {
		return authorization{}, "", func() {}, ErrUnavailable
	}
	auth, e := s.Identity.localSession(r.Context(), token)
	s.lookupLane.ReleaseAndDispatch(id + "-lookup")
	if e != nil {
		if miss, ok := s.Config.BearerMissIngress.reserve("", "", source, true); !ok || !miss.Start() {
			return authorization{}, "", func() {}, ErrCapacity
		}
		return authorization{}, "", func() {}, e
	}
	quota, ok := s.Config.DeliveryIngress.ReserveDelivery(auth.account.ID, auth.device.ID, source)
	if !ok {
		return authorization{}, "", func() {}, ErrCapacity
	}
	if !s.deliveryLane.Acquire(r.Context(), LaneRequest{ID: id + "-delivery", Source: source, Account: auth.account.ID}) {
		quota.RefundUnstarted()
		return authorization{}, "", func() {}, ErrUnavailable
	}
	if !quota.Start() {
		s.deliveryLane.ReleaseAndDispatch(id + "-delivery")
		return authorization{}, "", func() {}, ErrUnavailable
	}
	auth, e = s.Identity.authorizeKnown(r.Context(), token, auth, nil, false)
	if e != nil {
		s.deliveryLane.ReleaseAndDispatch(id + "-delivery")
		return authorization{}, "", func() {}, e
	}
	return auth, token, func() { s.deliveryLane.ReleaseAndDispatch(id + "-delivery") }, nil
}

func (s *Server) deliverySnapshot(ctx context.Context) (InventorySnapshot, error) {
	if s.Inventory == nil || ctx.Err() != nil {
		return nil, ErrUnavailable
	}
	snapshot, err := s.Inventory.Snapshot(ctx)
	if err == nil && snapshot == nil {
		err = ErrUnavailable
	}
	return snapshot, err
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
	if len(v) == 0 {
		return "", ErrUnauth
	}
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
	line := len(r.Method) + 1 + len(r.RequestURI) + 1 + len("HTTP/1.1") + 2
	lineLimit := maxLine
	if r.Method == http.MethodGet && r.URL.Path == discordCallback && r.URL.RawPath == "" && strings.SplitN(r.RequestURI, "?", 2)[0] == discordCallback {
		lineLimit = 8192
	}
	if line > lineLimit {
		return false
	}
	size := line + 2
	fields := 0
	if r.Host != "" {
		fields++
		size += len("Host: ") + len(r.Host) + len("\r\n")
	}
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
	if source := authenticatedProxySourceFromContext(r.Context()); source != "" {
		return source
	}
	host, _, e := net.SplitHostPort(r.RemoteAddr)
	if e != nil {
		host = r.RemoteAddr
	}
	if len(host) > 128 {
		host = host[:128]
	}
	if host == "" {
		return "unknown"
	}
	return host
}
func emptyBody(r *http.Request) bool {
	b, e := io.ReadAll(io.LimitReader(r.Body, 1))
	return e == nil && len(b) == 0
}
func decodeBody(w http.ResponseWriter, r *http.Request, v any) bool {
	types := r.Header.Values("Content-Type")
	if len(types) != 1 || !strings.EqualFold(strings.SplitN(types[0], ";", 2)[0], "application/json") {
		fail(w, 415, "unsupported_media_type", 0)
		return false
	}
	return decodeJSONBody(w, r, v, validJSONBytes)
}
func validJSONBytes(b []byte) bool {
	return json.Valid(b) && utf8.Valid(b) && !bytes.HasPrefix(b, []byte{0xef, 0xbb, 0xbf}) && uniqueJSON(b)
}
func decodeJSONBody(w http.ResponseWriter, r *http.Request, v any, validate func([]byte) bool) bool {
	b, e := io.ReadAll(http.MaxBytesReader(w, r.Body, maxBody))
	if e != nil {
		var over *http.MaxBytesError
		if errors.As(e, &over) {
			fail(w, 413, "request_too_large", 0)
		} else {
			fail(w, 400, "invalid_request", 0)
		}
		return false
	}
	defer clear(b)
	if !validate(b) {
		fail(w, 400, "invalid_request", 0)
		return false
	}
	var fields map[string]json.RawMessage
	if json.Unmarshal(b, &fields) != nil || fields == nil {
		fail(w, 400, "invalid_request", 0)
		return false
	}
	shape := reflect.TypeOf(v).Elem()
	for i := 0; i < shape.NumField(); i++ {
		name, _, optional := strings.Cut(shape.Field(i).Tag.Get("json"), ",omitempty")
		raw, present := fields[name]
		if (!present && !optional) || bytes.Equal(raw, []byte("null")) {
			fail(w, 400, "invalid_request", 0)
			return false
		}
		delete(fields, name)
	}
	if len(fields) != 0 || json.Unmarshal(b, v) != nil {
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
func (s *Server) deliver(w http.ResponseWriter, r *http.Request, b InventoryBlob, max int64, contentType string, requireBound bool, finish func(func()) error) {
	ctx := r.Context()
	if ctx.Err() != nil || b.Size < 1 || b.Size > max || b.Open == nil || len(b.SHA256) != 64 {
		fail(w, 503, "not_ready", 1)
		return
	}
	var stream io.Reader
	if requireBound && b.bound == nil {
		fromErr(w, ErrUnavailable)
		return
	}
	if b.bound == nil || !s.Config.QAStreamBoundInventory {
		spool, cleanup, err := s.spoolDelivery(ctx, b)
		if err != nil {
			fromErr(w, err)
			return
		}
		defer cleanup()
		stream = spool
	}
	if b.bound != nil {
		if int64(len(b.bound.data)) != b.Size || b.bound.sha != b.SHA256 {
			fromErr(w, ErrUnavailable)
			return
		}
		// The spool is a verification gate. The response always uses the
		// same immutable custody retained by the active signed snapshot.
		stream = strings.NewReader(b.bound.data)
	}
	var e error
	committed := false
	if e = finish(func() {
		w.Header().Set("Content-Type", contentType)
		w.Header().Set("Content-Length", strconv.FormatInt(b.Size, 10))
		w.WriteHeader(200)
		committed = true
	}); e != nil {
		if committed {
			panic(http.ErrAbortHandler)
		}
		if !committed {
			fromErr(w, e)
		}
		return
	}
	if !committed {
		fromErr(w, ErrUnavailable)
		return
	}
	// Both listeners abort on a short read, substitution or any other failure
	// after headers, without switching objects or appending an error.
	if _, err := io.CopyN(contextWriter{ctx, w}, stream, b.Size); err != nil {
		panic(http.ErrAbortHandler)
	}
}

func (s *Server) spoolDelivery(ctx context.Context, b InventoryBlob) (*os.File, func(), error) {
	rd, e := b.Open(ctx)
	if e != nil || rd == nil {
		return nil, nil, ErrUnavailable
	}
	var closeOnce sync.Once
	closeReader := func() { closeOnce.Do(func() { _ = rd.Close() }) }
	stopClose := context.AfterFunc(ctx, closeReader)
	defer func() {
		stopClose()
		closeReader()
	}()
	spool, e := os.CreateTemp(s.Config.SpoolDirectory, "motchi-delivery-*")
	if e != nil {
		return nil, nil, ErrUnavailable
	}
	name := spool.Name()
	cleanup := func() { _ = spool.Close(); _ = os.Remove(name) }
	keep := false
	defer func() {
		if !keep {
			cleanup()
		}
	}()
	h := sha256.New()
	reader := contextReader{ctx, rd}
	written, e := io.CopyN(io.MultiWriter(spool, h), reader, b.Size)
	if e != nil || written != b.Size {
		return nil, nil, ErrUnavailable
	}
	var extra [1]byte
	if n, readErr := reader.Read(extra[:]); n != 0 || readErr != io.EOF || hex.EncodeToString(h.Sum(nil)) != b.SHA256 {
		return nil, nil, ErrUnavailable
	}
	stopClose()
	closeReader()
	if _, e = spool.Seek(0, io.SeekStart); e != nil {
		return nil, nil, ErrUnavailable
	}
	keep = true
	return spool, cleanup, nil
}

type contextWriter struct {
	ctx context.Context
	io.Writer
}

type contextReader struct {
	ctx context.Context
	io.Reader
}

func (r contextReader) Read(p []byte) (int, error) {
	if err := r.ctx.Err(); err != nil {
		return 0, err
	}
	n, err := r.Reader.Read(p)
	if n == 0 && err == nil {
		err = io.ErrNoProgress
	}
	return n, err
}

func (w contextWriter) Write(p []byte) (int, error) {
	if err := w.ctx.Err(); err != nil {
		return 0, err
	}
	return w.Writer.Write(p)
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

func (w *statusWriter) Unwrap() http.ResponseWriter { return w.ResponseWriter }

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
	case r.URL.Path == discordStart:
		return "discord_start"
	case r.URL.Path == discordCallback:
		return "discord_callback"
	case r.URL.Path == discordConfirm:
		return "discord_confirm"
	case r.URL.Path == "/v2/sessions/discord":
		return "discord_login"
	case r.URL.Path == v2ChallengePath:
		return "device_challenge"
	case r.URL.Path == v2RefreshPath:
		return "session_refresh"
	case r.URL.Path == "/v1/sessions/current" || r.URL.Path == "/v2/sessions/current":
		return "session_revoke"
	case r.URL.Path == "/v1/me" || r.URL.Path == v2MePath:
		return "session_me"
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
