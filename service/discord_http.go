package service

import (
	"context"
	"crypto/hmac"
	"crypto/sha256"
	"encoding/base64"
	"errors"
	"fmt"
	"html"
	"io"
	"net/http"
	"net/url"
	"strconv"
	"strings"
	"time"
	"unicode"
	"unicode/utf8"
)

const (
	discordPollPath  = "/v2/sessions/discord"
	discordStart     = discordPollPath + "/start"
	discordCallback  = discordPollPath + "/callback"
	discordConfirm   = discordPollPath + "/confirm"
	discordCookie    = "__Host-motchi-discord"
	cookieFlags      = "; Secure; HttpOnly; SameSite=Lax; Path=/; Max-Age="
	completionCSP    = "default-src 'none'; form-action 'self'; frame-ancestors 'none'; base-uri 'none'"
	startPageCSP     = "default-src 'none'; form-action 'self' " + discordOrigin + "; frame-ancestors 'none'; base-uri 'none'"
	startPage        = `<!doctype html><html lang="en"><meta charset="utf-8"><title>Motchi sign-in</title><form method="post" action="` + discordStart + `"><label>Enter the start code shown in Motchi on this computer <input name="code" autocomplete="off" required></label><button>Open Discord</button></form></html>`
	confirmationPage = `<!doctype html><html lang="en"><meta charset="utf-8"><title>Confirm Motchi sign-in</title><form method="post" action="` + discordConfirm + `"><p>Continue only if you started this sign-in in Motchi on this computer. Use the confirmation code displayed in that helper.</p><label>Confirmation code <input name="code" autocomplete="off" required></label><button>Confirm this device</button></form></html>`
	waitingPage      = `<!doctype html><html lang="en"><meta charset="utf-8"><title>Verify Discord account</title><p>Waiting for Discord account verification.</p><a href="` + discordCallback + `">Check account</a></html>`
	accountPage      = `<!doctype html><html lang="en"><meta charset="utf-8"><title>Approve Discord account</title><p>Approve only your intended Discord account.</p><p>@%s (Discord ID %s)</p><form method="post" action="` + discordConfirm + `"><input type="hidden" name="claimToken" value="%s"><button name="approve" value="%s">Approve this account</button><button name="reject" value="%s">Reject this account</button></form></html>`
)

func browserPath(path string) bool {
	return path == discordStart || path == discordCallback || path == discordConfirm
}

func browserHTML(w http.ResponseWriter, body, csp string) {
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	w.Header().Set("Referrer-Policy", "same-origin")
	w.Header().Set("Content-Security-Policy", csp)
	w.WriteHeader(http.StatusOK)
	_, _ = io.WriteString(w, body)
}

func discordError(w http.ResponseWriter, err error) {
	var api *APIError
	switch {
	case errors.As(err, &api):
		fail(w, api.Status, api.Code, api.RetryAfter)
	case errors.Is(err, ErrUnauth):
		fail(w, 401, "authentication_failed", 0)
	default:
		fromErr(w, err)
	}
}

// Take the query before any downstream request handling. Its only consumer is
// the bounded callback parser. Logs and redirects use fixed route labels.
func stripCallbackQuery(r *http.Request) (*http.Request, string, bool) {
	if r.Method != http.MethodGet || r.URL.Path != discordCallback || r.URL.RawPath != "" {
		return r, "", false
	}
	path, raw, has := strings.Cut(r.RequestURI, "?")
	if path != discordCallback || !has || raw != r.URL.RawQuery {
		return r, "", false
	}
	clean := new(http.Request)
	*clean = *r
	u := *r.URL
	u.RawQuery, u.ForceQuery = "", false
	clean.URL, clean.RequestURI = &u, discordCallback
	return clean, raw, true
}

type discordCallbackInput struct{ State, Code, Error string }

func parseCallback(query string) (discordCallbackInput, bool) {
	var callback discordCallbackInput
	inputs := strings.Split(query, "&")
	if len(inputs) != 3 {
		return callback, false
	}
	values := make(map[string]string, 3)
	for _, field := range inputs {
		name, value, ok := strings.Cut(field, "=")
		if !ok {
			return callback, false
		}
		name, nameErr := url.QueryUnescape(name)
		value, valueErr := url.QueryUnescape(value)
		if nameErr != nil || valueErr != nil || !utf8.ValidString(name) || !utf8.ValidString(value) || strings.ContainsFunc(name, unicode.IsControl) || strings.ContainsFunc(value, unicode.IsControl) {
			return callback, false
		}
		if _, found := values[name]; found {
			return callback, false
		}
		switch name {
		case "iss", "state", "code", "error":
			values[name] = value
		default:
			return callback, false
		}
	}
	state, code, denial := values["state"], values["code"], values["error"]
	_, stateOK := canonicalB64(state, 32)
	_, hasCode := values["code"]
	_, hasError := values["error"]
	return discordCallbackInput{State: state, Code: code, Error: denial}, stateOK && values["iss"] == discordOrigin &&
		(hasCode && !hasError && len(code) >= 1 && len(code) <= 2048 || hasError && !hasCode && denial == "access_denied")
}

func browserBinding(r *http.Request) ([32]byte, bool) {
	var digest [32]byte
	seen := false
	for _, header := range r.Header.Values("Cookie") {
		for _, pair := range strings.Split(header, ";") {
			name, value, eq := strings.Cut(strings.TrimLeft(pair, " \t"), "=")
			if strings.TrimSpace(name) != discordCookie {
				continue
			}
			raw, ok := canonicalB64(value, 32)
			if seen || name != discordCookie || !eq || !ok {
				return [32]byte{}, false
			}
			seen, digest = true, sha256.Sum256(raw)
		}
	}
	return digest, true
}

type confirmInput struct {
	Code, Action, ID string
	Token            [32]byte
}

func browserForm(w http.ResponseWriter, r *http.Request, origin string, limit int) (confirmInput, bool) {
	var in confirmInput
	origins := r.Header.Values("Origin")
	if len(origins) != 1 || origins[0] != origin {
		fail(w, 400, "invalid_request", 0)
		return in, false
	}
	if !exactMediaType(r, formType) || len(r.Header.Values("Content-Encoding")) != 0 {
		fail(w, 415, "unsupported_media_type", 0)
		return in, false
	}
	body, err := io.ReadAll(http.MaxBytesReader(w, r.Body, int64(limit)))
	defer clear(body)
	if err != nil {
		var over *http.MaxBytesError
		if errors.As(err, &over) {
			fail(w, 413, "request_too_large", 0)
		} else {
			fail(w, 400, "invalid_request", 0)
		}
		return in, false
	}
	if code, ok := strings.CutPrefix(string(body), "code="); ok && localCodeFormat.MatchString(code) {
		return confirmInput{Code: code}, true
	}
	if limit == 83 {
		fields, has := strings.CutPrefix(string(body), "claimToken=")
		token, decision, _ := strings.Cut(fields, "&")
		action, id, _ := strings.Cut(decision, "=")
		raw, valid := canonicalB64(token, 32)
		if has && valid && (action == "approve" || action == "reject") && validDiscordID(id) {
			return confirmInput{Action: action, ID: id, Token: [32]byte(raw)}, true
		}
	}
	fail(w, 400, "invalid_request", 0)
	return in, false
}

func exactMediaType(r *http.Request, mediaType string) bool {
	values := r.Header.Values("Content-Type")
	return len(values) == 1 && values[0] == mediaType
}

func (s *Server) discordBrowser(w http.ResponseWriter, r *http.Request, rawQuery string, hasQuery bool) {
	f, ctx := s.DiscordV2, r.Context()
	source := clientSource(r)
	if err := s.browserIngress.admitIngress(source); err != nil {
		discordError(w, err)
		return
	}
	if len(r.Header.Values("Authorization")) != 0 || r.Method == http.MethodGet && (len(r.Header.Values("Content-Encoding")) != 0 || !emptyBody(r)) {
		fail(w, 400, "invalid_request", 0)
		return
	}
	binding, ok := browserBinding(r)
	if !ok {
		fail(w, 400, "invalid_request", 0)
		return
	}
	var callback discordCallbackInput
	var in confirmInput
	selector := DiscordSelector{Browser: binding}
	switch {
	case hasQuery:
		callback, ok = parseCallback(rawQuery)
		if !ok {
			fail(w, 400, "invalid_request", 0)
			return
		}
		selector.State = callback.State
	case r.Method == http.MethodPost:
		limit := 83
		if r.URL.Path == discordStart {
			limit = 17
		}
		in, ok = browserForm(w, r, f.provider.config.PublicURL, limit)
		if !ok {
			return
		}
	}
	laneID := RequestIDFromContext(ctx) + "-browser"
	account := ""
	for {
		if !s.browserLane.Acquire(ctx, LaneRequest{ID: laneID, Source: source, Account: account}) {
			discordError(w, ErrUnavailable)
			return
		}
		nextAccount, err := func() (string, error) {
			defer s.browserLane.ReleaseAndDispatch(laneID)
			return s.browserStep(w, r, selector, account, in, callback, hasQuery)
		}()
		if err != nil {
			discordError(w, err)
			return
		}
		if nextAccount == "" {
			return
		}
		account = nextAccount
	}
}

func (s *Server) browserStep(w http.ResponseWriter, r *http.Request, selector DiscordSelector, allowedAccount string, in confirmInput, callback discordCallbackInput, hasQuery bool) (string, error) {
	f, ctx := s.DiscordV2, r.Context()
	if r.URL.Path == discordStart {
		if r.Method == http.MethodGet {
			browserHTML(w, startPage, startPageCSP)
			return "", nil
		}
		return "", f.bindBrowser(w, ctx, in.Code)
	}
	page := confirmationPage
	status := http.StatusOK
	var nextAccount string
	var outcome error
	var terminalID string
	visit := func(c *DiscordClaim, tx DiscordTransaction) error {
		if c != nil && c.Operation != "discord" {
			c = nil
		}
		wasActive := c != nil && c.Phase != DiscordTerminal
		var callbackTime, confirmAt V2Time
		var live bool
		validCodeCallback := hasQuery && c != nil && c.Phase == DiscordBound && callback.Error == "" &&
			selector.Browser != ([32]byte{}) && hmac.Equal(c.Browser[:], selector.Browser[:])
		if validCodeCallback {
			var sampleErr error
			callbackTime, sampleErr = f.timeSample()
			if sampleErr != nil {
				// A failed qualified sample makes this callback non-live. Keep
				// processing it through the existing terminal denial transaction.
				live = false
			} else {
				live = f.liveAt(c, callbackTime)
			}
		} else {
			// One sample decides liveness and stamps any confirmation it admits.
			var cause string
			confirmAt, cause = f.livenessAt(c)
			live = cause == ""
			if !live && c != nil {
				c.Terminate()
			}
		}
		if wasActive {
			defer func() {
				if c.Phase == DiscordTerminal {
					terminalID = c.ID
				}
			}()
		}
		if validCodeCallback && !live {
			// Preserve live()'s expiry semantics while reusing the qualified
			// sample used for the callback decision and audit timestamp.
			c.Terminate()
		}
		bound := !hasQuery || live && selector.Browser != ([32]byte{}) && hmac.Equal(c.Browser[:], selector.Browser[:])
		if live && bound && c.Identity.UserID != "" && c.Identity.UserID != allowedAccount {
			nextAccount = c.Identity.UserID
			return nil
		}
		switch {
		case hasQuery:
			status = http.StatusSeeOther
			return f.stageCallback(ctx, c, tx, live, selector.Browser, callback, callbackTime)
		case r.Method == http.MethodGet:
			if live && c.Phase == DiscordAwaitingApproval {
				i := c.Identity
				page = fmt.Sprintf(accountPage, html.EscapeString(i.Username), i.UserID, base64.RawURLEncoding.EncodeToString(c.Decision[:]), i.UserID, i.UserID)
			} else if live && (c.Phase == DiscordAvailable || c.Phase == DiscordExchanging) {
				page = waitingPage
			}
		default:
			if !live {
				outcome = ErrUnauth
				return nil
			}
			status, outcome = f.confirmBrowser(ctx, c, tx, in, confirmAt)
			page = waitingPage
			if outcome != nil && !errors.Is(outcome, ErrUnauth) {
				return outcome
			}
		}
		return nil
	}
	lookup := selector
	if hasQuery {
		lookup.Browser = [32]byte{}
	}
	if lookup == (DiscordSelector{}) {
		_ = visit(nil, nil)
	} else if err := f.store.UpdateDiscord(ctx, lookup, visit); err != nil {
		if terminalID != "" {
			f.cleanup(ctx, terminalID, "request_termination")
		}
		return "", ErrUnavailable
	}
	if nextAccount != "" || outcome != nil {
		return nextAccount, outcome
	}
	switch status {
	case http.StatusSeeOther:
		w.Header().Set("Location", discordCallback)
		w.WriteHeader(status)
	case http.StatusNoContent:
		w.Header().Set("Set-Cookie", discordCookie+"="+cookieFlags+"0")
		w.WriteHeader(status)
	default:
		browserHTML(w, page, completionCSP)
	}
	return "", nil
}

func (f *DiscordV2) bindBrowser(w http.ResponseWriter, ctx context.Context, code string) error {
	raw, err := randomToken()
	if err != nil {
		return ErrUnavailable
	}
	var age int
	var state, pkce string
	err = f.store.UpdateDiscord(ctx, DiscordSelector{Start: codeCommitment("START", code)}, func(c *DiscordClaim, tx DiscordTransaction) error {
		if !f.live(c) || c.Phase != DiscordUnbound {
			if c != nil {
				return tx.Audit(f.audit(ctx, c, "discord.start", "deny", "spent_or_expired"))
			}
			return nil
		}
		now, sampleErr := f.timeSample()
		if sampleErr != nil {
			return ErrUnavailable
		}
		age = int(min(c.ExpiresAt.Sub(now.Upper), c.MonoUntil-now.Mono) / time.Second)
		if age < 1 {
			return nil
		}
		c.Phase, c.Browser = DiscordBound, sha256.Sum256(raw)
		state, pkce = c.State, base64.RawURLEncoding.EncodeToString(c.PKCE[:])
		return tx.Audit(f.auditAt(ctx, c, "discord.start", "allow", "bound", now.Lower))
	})
	if err != nil {
		return ErrUnavailable
	}
	if age < 1 {
		return ErrUnauth
	}
	cfg := f.provider.config
	params := url.Values{"client_id": {cfg.DiscordClientID}, "redirect_uri": {cfg.DiscordRedirectURI}, "state": {state},
		"response_type": {"code"}, "scope": {"identify"}, "code_challenge_method": {"S256"}, "code_challenge": {pkce}}
	w.Header().Set("Location", discordAuthorize+"?"+params.Encode())
	w.Header().Set("Set-Cookie", discordCookie+"="+base64.RawURLEncoding.EncodeToString(raw)+cookieFlags+strconv.Itoa(age))
	w.WriteHeader(http.StatusSeeOther)
	return nil
}

func (f *DiscordV2) stageCallback(ctx context.Context, c *DiscordClaim, tx DiscordTransaction, live bool, binding [32]byte, in discordCallbackInput, now V2Time) error {
	if c == nil {
		return nil
	}
	if !live || c.Phase != DiscordBound {
		return tx.Audit(f.audit(ctx, c, "discord.callback", "deny", "replay_or_expired"))
	}
	if binding == ([32]byte{}) || !hmac.Equal(c.Browser[:], binding[:]) {
		return tx.Audit(f.audit(ctx, c, "discord.callback", "deny", "browser_binding"))
	}
	if in.Error == "access_denied" {
		audit := f.audit(ctx, c, "discord.callback", "deny", "access_denied")
		c.Terminate()
		return tx.Audit(audit)
	}
	c.Phase, c.Code = DiscordStaged, in.Code
	return tx.Audit(f.auditAt(ctx, c, "discord.callback", "allow", "staged", now.Lower))
}

// confirmBrowser applies a browser confirmation. now is the qualified sample that
// decided the claim was live; any allow row it stages is stamped from that sample.
func (f *DiscordV2) confirmBrowser(ctx context.Context, c *DiscordClaim, tx DiscordTransaction, in confirmInput, now V2Time) (int, error) {
	deny := func(reason string, terminal bool) (int, error) {
		audit := f.audit(ctx, c, "discord.confirm", "deny", reason)
		if terminal {
			c.Terminate()
		}
		if err := tx.Audit(audit); err != nil {
			return 0, ErrUnavailable
		}
		return 0, ErrUnauth
	}
	if in.Code != "" {
		if c.Phase != DiscordStaged {
			return deny("wrong_phase", false)
		}
		digest := codeCommitment("CONFIRM", in.Code)
		if !hmac.Equal(c.Confirm[:], digest[:]) {
			return deny("local_confirmation", true)
		}
		c.Phase, c.Confirm = DiscordAvailable, [32]byte{}
		if err := f.allowConfirm(ctx, c, tx, "confirmed", now); err != nil {
			return 0, err
		}
		return 200, nil
	}
	if c.Phase != DiscordAwaitingApproval || !hmac.Equal(c.Decision[:], in.Token[:]) {
		return deny("claim_binding", false)
	}
	if in.ID != c.Identity.UserID {
		return deny("account_binding", true)
	}
	if in.Action == "reject" {
		audit := f.audit(ctx, c, "discord.confirm", "deny", "account_rejected")
		c.Terminate()
		if err := tx.Audit(audit); err != nil {
			return 0, ErrUnavailable
		}
	} else {
		c.Phase, c.Browser, c.Decision = DiscordApproved, [32]byte{}, [32]byte{}
		c.Identity.Username = ""
		if err := f.allowConfirm(ctx, c, tx, "approved", now); err != nil {
			return 0, err
		}
	}
	return 204, nil
}

// allowConfirm stages the durable success row for a browser confirmation in the
// same transaction as its phase change. Its event time is the lower bound of the
// sample that decided liveness, so it is never after the cutoff that admitted the
// confirmation. A failed audit stage rolls the phase change back. Accepted time
// does not advance.
func (f *DiscordV2) allowConfirm(ctx context.Context, c *DiscordClaim, tx DiscordTransaction, reason string, now V2Time) error {
	if err := tx.Audit(f.auditAt(ctx, c, "discord.confirm", "allow", reason, now.Lower)); err != nil {
		return ErrUnavailable
	}
	return nil
}

func (s *Server) discordChallenge(w http.ResponseWriter, r *http.Request) {
	var in discordChallengeInput
	if !decodeV2AuthBody(w, r, &in) {
		return
	}
	c, err := s.DiscordV2.challenge(r.Context(), in)
	if err != nil {
		discordError(w, err)
		return
	}
	writeJSON(w, 201, map[string]any{"challengeId": c.ID, "challenge": base64.RawURLEncoding.EncodeToString(c.Nonce), "state": c.State, "expiresAt": c.ExpiresAt})
}

func decodeV2AuthBody(w http.ResponseWriter, r *http.Request, out any) bool {
	if len(r.Header.Values("Authorization")) != 0 {
		fail(w, 400, "invalid_request", 0)
		return false
	}
	if !exactMediaType(r, "application/json") || len(r.Header.Values("Content-Encoding")) != 0 {
		fail(w, 415, "unsupported_media_type", 0)
		return false
	}
	return decodeJSONBody(w, r, out, strictV2JSON)
}

func (s *Server) discordPoll(w http.ResponseWriter, r *http.Request) {
	f, ctx := s.DiscordV2, r.Context()
	var in discordPoll
	if !decodeV2AuthBody(w, r, &in) {
		return
	}
	if !in.syntactic() {
		discordError(w, ErrInvalid)
		return
	}
	if len(s.Config.V2BindingKey) < 32 {
		discordError(w, ErrUnavailable)
		return
	}
	laneID, source := RequestIDFromContext(ctx)+"-auth", clientSource(r)
	if !s.authLane.Acquire(ctx, LaneRequest{ID: laneID, Source: source}) {
		discordError(w, ErrUnavailable)
		return
	}
	releaseLane := func() { s.authLane.ReleaseAndDispatch(laneID) }
	defer func() { releaseLane() }()
	// The replay audit below runs while holding the bounded auth permit, so a
	// stalled journal sync cannot leave replay handlers waiting outside the
	// eight-slot lane.
	releaseFence, err := f.fence(in.ID)
	if err != nil {
		if errors.Is(err, ErrUnauth) {
			err = f.auditConcurrentPoll(ctx, in.ID)
		}
		discordError(w, err)
		return
	}
	defer releaseFence()
	digest := hwidDigest(s.Config.V2BindingKey, in.HWID)
	work, err := f.pollWork(ctx, in, digest)
	if err != nil {
		discordError(w, err)
		return
	}
	if work.ID != "" {
		workCtx, cancel := f.workContext(ctx, work)
		defer cancel()
		if work.Phase == DiscordExchanging {
			err := f.exchange(workCtx, &work, in.Verifier)
			if err != nil {
				if !errors.Is(err, errProviderUnavailableUncommitted) {
					f.cleanup(ctx, work.ID, "exchange_processing")
				}
				discordError(w, err)
				return
			}
		} else {
			releaseLane()
			releaseLane = func() {}
			if !s.authLane.Acquire(workCtx, LaneRequest{ID: laneID, Source: source, Account: work.Identity.UserID}) {
				f.cleanup(ctx, work.ID, "lane_refused")
				if f.remaining(&work) <= 0 {
					discordError(w, ErrUnauth)
				} else {
					discordError(w, ErrUnavailable)
				}
				return
			}
			releaseLane = func() { s.authLane.ReleaseAndDispatch(laneID) }
			out, err := f.issue(workCtx, work, s.Config.V2BindingKey, digest, in.Remember)
			if err != nil {
				if !errors.Is(err, errProviderUnavailableUncommitted) {
					f.cleanup(ctx, work.ID, "issuance_processing")
				}
				discordError(w, err)
				return
			}
			writeJSON(w, 201, out)
			return
		}
	}
	w.Header().Set("Retry-After", "10")
	w.WriteHeader(http.StatusAccepted)
}
