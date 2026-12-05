package service

import (
	"context"
	"encoding/json"
	"errors"
	"io"
	"net/http"
	"net/url"
	"strings"
	"time"
	"unicode"
	"unicode/utf8"
)

const (
	discordOrigin    = "https://discord.com"
	discordAuthorize = discordOrigin + "/oauth2/authorize"
	discordAPI       = discordOrigin + "/api/v10"
	discordToken     = discordAPI + "/oauth2/token"
	discordUser      = discordAPI + "/users/@me"
	formType         = "application/x-www-form-urlencoded"
	providerBudget   = 5 * time.Second
)

// DiscordREST is the V2 identity/entitlement side of DiscordClient. The
// legacy fixture code exchange stays separate from confidential V2 redemption.
// Implementations honor cancellation and never record credentials or raw errors.
type DiscordREST interface {
	Identity(context.Context, string) (DiscordIdentity, error)
	Membership(context.Context, string) (DiscordMembership, error)
}

type discordProvider struct {
	config Config
	http   *http.Client
}

type discordTransport struct{ http.RoundTripper }

func (t discordTransport) RoundTrip(r *http.Request) (*http.Response, error) {
	resp, err := t.RoundTripper.RoundTrip(r)
	if err == nil && resp.StatusCode >= 300 && resp.StatusCode < 400 {
		// Client parses Location before calling CheckRedirect. Strip an invalid
		// Location so the received 3xx still maps to authentication failure.
		if _, err := resp.Location(); err != nil {
			resp.Header.Del("Location")
		}
	}
	return resp, err
}

func (p discordProvider) redeem(ctx context.Context, code, verifier string) (string, error) {
	form := url.Values{
		"grant_type": {"authorization_code"}, "code": {code}, "code_verifier": {verifier},
		"redirect_uri": {p.config.DiscordRedirectURI}, "client_id": {p.config.DiscordClientID}, "client_secret": {p.config.DiscordClientSecret},
	}
	var fields map[string]json.RawMessage
	if err := p.request(ctx, http.MethodPost, discordToken, form.Encode(), "", &fields); err != nil {
		return "", err
	}
	var token, kind string
	if json.Unmarshal(fields["access_token"], &token) != nil || !validProviderCredential(token) ||
		json.Unmarshal(fields["token_type"], &kind) != nil || !strings.EqualFold(kind, "Bearer") {
		return "", ErrUnauth
	}
	return token, nil
}

func (p discordProvider) Identity(ctx context.Context, token string) (DiscordIdentity, error) {
	var fields map[string]json.RawMessage
	if err := p.request(ctx, http.MethodGet, discordUser, "", "Bearer "+token, &fields); err != nil {
		return DiscordIdentity{}, err
	}
	var id DiscordIdentity
	if json.Unmarshal(fields["id"], &id.UserID) != nil || json.Unmarshal(fields["username"], &id.Username) != nil || !validIdentity(id) {
		return DiscordIdentity{}, ErrUnauth
	}
	return id, nil
}

func (p discordProvider) Membership(ctx context.Context, user string) (DiscordMembership, error) {
	if !validDiscordID(user) {
		return DiscordMembership{}, ErrUnauth
	}
	endpoint := discordAPI + "/guilds/" + p.config.DiscordGuildID + "/members/" + user
	var fields map[string]json.RawMessage
	err := p.request(ctx, http.MethodGet, endpoint, "", "Bot "+p.config.DiscordBotToken, &fields)
	if err == ErrNotFound {
		return DiscordMembership{}, nil
	}
	if err != nil {
		return DiscordMembership{}, err
	}
	var roles []string
	if json.Unmarshal(fields["roles"], &roles) != nil || roles == nil {
		return DiscordMembership{}, ErrUnauth
	}
	for _, role := range roles {
		if !validDiscordID(role) {
			return DiscordMembership{}, ErrUnauth
		}
	}
	return DiscordMembership{InGuild: true, RoleIDs: roles}, nil
}

func (p discordProvider) request(ctx context.Context, method, endpoint, body, authorization string, fields *map[string]json.RawMessage) error {
	ctx, cancel := context.WithTimeout(ctx, providerBudget)
	defer cancel()
	req, err := http.NewRequestWithContext(ctx, method, endpoint, strings.NewReader(body))
	if err != nil {
		return ErrUnauth
	}
	// Do not retain a reconstructible credential body for a transport retry.
	req.GetBody = nil
	if method == http.MethodPost {
		req.Header.Set("Content-Type", formType)
	}
	if authorization != "" {
		req.Header.Set("Authorization", authorization)
	}
	resp, err := p.http.Do(req)
	if err != nil {
		switch {
		case errors.Is(err, ErrUnauth):
			return ErrUnauth
		case errors.Is(err, ErrForbidden):
			return ErrForbidden
		case errors.Is(err, ErrNotFound):
			// Not a received nonmember answer: stay fail closed, but no outage.
			return errors.Join(ErrUnavailable, ErrNotFound)
		}
		return transportFailure(err)
	}
	defer resp.Body.Close()
	switch {
	case resp.StatusCode == 429 || resp.StatusCode >= 500:
		return ErrUnavailable
	case resp.StatusCode == 404 && strings.HasPrefix(endpoint, discordAPI+"/guilds/"):
		return ErrNotFound
	case resp.StatusCode != 200:
		return ErrUnauth
	}
	const maxProviderJSON = 16 * 1024
	b, err := io.ReadAll(io.LimitReader(resp.Body, maxProviderJSON+1))
	defer clear(b)
	if err != nil {
		return transportFailure(err)
	}
	if len(b) > maxProviderJSON || !strictV2JSON(b) || json.Unmarshal(b, fields) != nil || *fields == nil {
		return ErrUnauth
	}
	return nil
}

func validProviderCredential(s string) bool {
	return len(s) > 0 && len(s) <= 2048 && !strings.ContainsFunc(s, func(r rune) bool { return r < 33 || r > 126 })
}

func validIdentity(i DiscordIdentity) bool {
	return validDiscordID(i.UserID) && len(i.Username) >= 1 && len(i.Username) <= 128 && utf8.ValidString(i.Username) && !strings.ContainsFunc(i.Username, unicode.IsControl)
}

// transportFailure is unavailable to every caller. Cancellation keeps its
// category so it is never recorded as a provider outage.
func transportFailure(err error) error {
	if errors.Is(err, context.Canceled) {
		return errors.Join(ErrUnavailable, context.Canceled)
	}
	return ErrUnavailable
}
