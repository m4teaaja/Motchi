package service

import (
	"context"
	"crypto/sha256"
	"encoding/json"
	"errors"
	"net/http"
	"strings"
	"time"
)

const (
	v2ChallengePath = "/v2/device/challenges"
	v2RefreshPath   = "/v2/sessions/refresh"
	v2MePath        = "/v2/me"
	v2CurrentPath   = "/v2/sessions/current"
	v2AdminPrefix   = "/v2/admin/accounts/"
)

func v2AdminPath(path string) (id, action string, ok bool) {
	rest, prefixed := strings.CutPrefix(path, v2AdminPrefix)
	id, action, split := strings.Cut(rest, "/")
	if !prefixed || !split || !validDiscordID(id) {
		return "", "", false
	}
	switch action {
	case "devices", "devices/hwid-reset", "devices/revoke", "disable":
		return id, action, true
	}
	return "", "", false
}

func publicV2Method(path string) string {
	switch path {
	case discordStart:
		return "GET, POST"
	case discordCallback, v2MePath:
		return http.MethodGet
	case discordConfirm, discordPollPath, v2ChallengePath, v2RefreshPath:
		return http.MethodPost
	case v2CurrentPath:
		return http.MethodDelete
	}
	if _, action, ok := v2AdminPath(path); ok {
		if action == "devices" {
			return http.MethodGet
		}
		return http.MethodPost
	}
	if isDeliveryPath(path) {
		return http.MethodGet
	}
	return ""
}

func v2AuthPath(path string) bool {
	return path == v2ChallengePath || path == discordPollPath || path == v2RefreshPath
}

func (s *Server) publicV2(w http.ResponseWriter, r *http.Request, callbackQuery string, hasCallbackQuery bool) {
	path := r.URL.Path
	if browserPath(path) {
		s.discordBrowser(w, r, callbackQuery, hasCallbackQuery)
		return
	}
	if v2AuthPath(path) {
		if err := s.Config.LoginIngress.admitIngress(clientSource(r)); err != nil {
			if path == v2RefreshPath && errors.Is(err, ErrUnavailable) {
				err = refundRefresh()
			}
			discordError(w, err)
			return
		}
		switch path {
		case discordPollPath:
			s.discordPoll(w, r)
		case v2RefreshPath:
			s.v2Refresh(w, r)
		case v2ChallengePath:
			ctx := r.Context()
			lane := LaneRequest{ID: RequestIDFromContext(ctx), Source: clientSource(r)}
			if !s.authLane.Acquire(ctx, lane) {
				discordError(w, ErrUnavailable)
				return
			}
			defer s.authLane.ReleaseAndDispatch(lane.ID)
			s.discordChallenge(w, r)
		}
		return
	}
	if r.Method != http.MethodPost && !emptyBody(r) {
		fail(w, 400, "invalid_request", 0)
		return
	}
	switch {
	case path == v2MePath:
		s.v2Me(w, r)
	case strings.HasPrefix(path, "/v1/releases/metadata/"):
		s.release(w, r, true, false)
	case strings.HasPrefix(path, "/v1/releases/targets/"):
		s.release(w, r, true, true)
	default:
		s.v2Protected(w, r)
	}
}

func (s *Server) v2Refresh(w http.ResponseWriter, r *http.Request) {
	var in refreshInput
	if !decodeV2AuthBody(w, r, &in) {
		return
	}
	digest, ok := in.decode()
	in.Token = ""
	if !ok {
		discordError(w, ErrInvalid)
		return
	}
	if len(s.Config.V2BindingKey) < 32 {
		discordError(w, refundRefresh())
		return
	}
	f, ctx := s.DiscordV2, r.Context()
	lane := LaneRequest{ID: RequestIDFromContext(ctx), Source: clientSource(r)}
	if !s.authLane.Acquire(ctx, lane) {
		discordError(w, refundRefresh())
		return
	}
	releaseLane := func() { s.authLane.ReleaseAndDispatch(lane.ID) }
	defer func() { releaseLane() }()
	// The replay audit below runs while holding the bounded auth permit.
	release, err := f.fence(in.ID)
	if err != nil {
		if errors.Is(err, ErrUnauth) {
			err = f.auditConcurrentPoll(ctx, in.ID)
		}
		if !errors.Is(err, ErrUnauth) {
			err = refundRefresh()
		}
		discordError(w, err)
		return
	}
	defer release()
	work, account, err := f.claimRefresh(ctx, in, digest, s.Config.V2BindingKey)
	releaseLane()
	releaseLane = func() {}
	if err != nil {
		discordError(w, err)
		return
	}
	workCtx, cancel := f.workContext(ctx, work)
	defer cancel()
	lane.Account = account
	if !s.authLane.Acquire(workCtx, lane) {
		if f.remaining(&work) <= 0 {
			discordError(w, ErrUnauth)
		} else {
			discordError(w, refundRefresh())
		}
		return
	}
	releaseLane = func() { s.authLane.ReleaseAndDispatch(lane.ID) }
	out, err := f.rotate(workCtx, work, account, digest, s.Config.V2BindingKey)
	if err != nil {
		discordError(w, err)
		return
	}
	writeJSON(w, 200, out)
}

type v2Bearer struct {
	digest          [32]byte
	account, device string
	expires         time.Time
}

func (b v2Bearer) sameAccount(a *V2Account) bool {
	return a != nil && (b.account == "" || b.account == a.DiscordID && b.device == a.Device.ID)
}

func (s *Server) v2Lookup(r *http.Request) (v2Bearer, error) {
	ctx, source := r.Context(), clientSource(r)
	token, err := bearer(r)
	presented := len(r.Header.Values("Authorization")) != 0
	raw, canonical := canonicalB64(token, 32)
	defer clear(raw)
	if err == nil && !canonical {
		err = ErrUnauth
	}
	var b v2Bearer
	if err == nil {
		if len(s.Config.V2BindingKey) < 32 {
			return b, ErrUnavailable
		}
		lane := LaneRequest{ID: RequestIDFromContext(ctx), Source: source}
		if !s.lookupLane.Acquire(ctx, lane) {
			return b, ErrUnavailable
		}
		b.digest = sha256.Sum256(raw)
		b, err = s.v2Resolve(ctx, b)
		s.lookupLane.ReleaseAndDispatch(lane.ID)
	}
	if presented && errors.Is(err, ErrUnauth) {
		if miss := s.Config.BearerMissIngress.admitIngress(source); miss != nil {
			err = miss
		}
	}
	return b, err
}

func (s *Server) v2Resolve(ctx context.Context, b v2Bearer) (v2Bearer, error) {
	f := s.DiscordV2
	outcome := error(ErrUnauth)
	err := f.store.UpdateV2(ctx, func(tx V2Transaction) error {
		now, err := f.acceptTime(tx)
		if err != nil {
			return err
		}
		a, err := tx.Access(b.digest)
		if a == nil || err != nil {
			return err
		}
		token := a.access(b.digest)
		if token == nil || !token.live(now, a, false) {
			event := v2Audit(ctx, now, s.Config.V2BindingKey, a.DiscordID, a.DiscordID, "bearer.authorization", "deny", "invalidated")
			return tx.Audit(event)
		}
		b.account, b.device, b.expires = a.DiscordID, a.Device.ID, token.ExpiresAt
		outcome = nil
		return nil
	})
	if err != nil {
		return v2Bearer{}, ErrUnavailable
	}
	return b, outcome
}

func (s *Server) v2AdmitDelivery(r *http.Request) (v2Bearer, func(), error) {
	b, err := s.v2Lookup(r)
	if err != nil {
		return b, nil, err
	}
	lane := LaneRequest{ID: RequestIDFromContext(r.Context()), Source: clientSource(r), Account: b.account}
	quota, err := s.Config.DeliveryIngress.reserveDelivery(lane.Account, b.device, lane.Source)
	if err != nil {
		return b, nil, err
	}
	if !s.deliveryLane.Acquire(r.Context(), lane) {
		quota.RefundUnstarted()
		return b, nil, ErrUnavailable
	}
	release := func() { s.deliveryLane.ReleaseAndDispatch(lane.ID) }
	if r.Context().Err() != nil {
		quota.RefundUnstarted()
		release()
		return b, nil, ErrUnavailable
	}
	if !quota.Start() {
		release()
		return b, nil, ErrUnavailable
	}
	return b, release, nil
}

func (s *Server) v2Me(w http.ResponseWriter, r *http.Request) {
	b, release, err := s.v2AdmitDelivery(r)
	if err != nil {
		v2ProtectedError(w, err)
		return
	}
	defer release()
	grant, err := s.v2Authorize(r.Context(), b, nil, false)
	if err != nil {
		v2ProtectedError(w, err)
		return
	}
	var body []byte
	err = s.v2Guard(r.Context(), b, nil, false, grant, func(current v2Grant) error {
		var err error
		body, err = json.Marshal(V2Me{Account: b.account, Device: b.device, Entitlements: current.channels(), ExpiresAt: b.expires})
		if err != nil || len(body) > 4096 {
			return &APIError{Status: 500, Code: "internal_error"}
		}
		w.Header().Set("Content-Type", "application/json; charset=utf-8")
		w.WriteHeader(200)
		return nil
	})
	if err != nil {
		v2ProtectedError(w, s.v2FinalError(r.Context(), b, err))
		return
	}
	_, _ = w.Write(body)
}
