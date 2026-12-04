package provisioner

import (
	"bytes"
	"context"
	json "encoding/json/v2"
	"errors"
	"io"
	"mime"
	"net/http"
	"regexp"
	"strconv"
	"strings"
	"time"
	"unicode/utf8"

	policy "github.com/m4teaaja/Motchi/release/policy"
)

var (
	v1Account   = regexp.MustCompile("^[a-z0-9][a-z0-9._-]{0,63}$")
	v1Token     = regexp.MustCompile("^[A-Za-z0-9_-]{43}$")
	v1RequestID = regexp.MustCompile("^[0-9a-f]{32}$")
	v1Target    = regexp.MustCompile("^[0-9a-f]{64}\\.[a-z0-9][a-z0-9.-]{0,95}$")
	v1Metadata  = regexp.MustCompile("^(timestamp\\.json|[1-9][0-9]{0,9}\\.(root|snapshot|targets|stable|beta|dev)\\.json)$")
)

func validTargetName(name string) bool {
	return v1Target.MatchString(name) && !strings.HasSuffix(name, ".")
}

type v1Session struct {
	Token     authToken `json:"accessToken"`
	Account   string    `json:"account"`
	Channels  []Channel `json:"entitlements"`
	ExpiresAt string    `json:"expiresAt"`
}

type authToken []byte

func (t *authToken) UnmarshalJSON(raw []byte) error {
	if len(raw) != 45 || raw[0] != '"' || raw[44] != '"' || !v1Token.Match(raw[1:44]) {
		return errors.New("invalid session credential")
	}
	*t = append((*t)[:0], raw[1:44]...)
	return nil
}

type v1Me struct {
	Account   string    `json:"account"`
	Channels  []Channel `json:"entitlements"`
	ExpiresAt string    `json:"expiresAt"`
}

func validAccount(account, expiry string, channels []Channel, now time.Time) bool {
	expires, err := time.Parse(time.RFC3339Nano, expiry)
	return v1Account.MatchString(account) && strings.HasSuffix(expiry, "Z") && err == nil &&
		!now.IsZero() && now.Before(expires) && channels != nil && validChannels(channels)
}

// authenticateV1 is reached only by the explicit frozen-contract fixture.
// Device authentication uses DeviceAuthenticator and never routes here.
func (c *HTTPClient) authenticateV1(ctx context.Context, creds DeviceCredential) (Session, []Channel, error) {
	user, password, err := splitV1Credentials(creds)
	if err != nil {
		return nil, nil, err
	}
	body := make([]byte, 0, 32+len(user)+6*len(password))
	body = append(body, "{\"username\":\""...)
	body = append(body, user...)
	body = append(body, "\",\"password\":\""...)
	// Encode password bytes directly so the request's owned buffer is wipeable.
	const hex = "0123456789abcdef"
	for _, b := range password {
		switch {
		case b == '"' || b == '\\':
			body = append(body, '\\', b)
		case b < 0x20:
			body = append(body, '\\', 'u', '0', '0', hex[b>>4], hex[b&15])
		default:
			body = append(body, b)
		}
	}
	body = append(body, '"', '}')
	defer wipe(body)
	data, err := c.v1Bytes(ctx, http.MethodPost, "/v1/sessions", nil, bytes.NewReader(body), http.StatusCreated, maxJSONBytes)
	if err != nil {
		return nil, nil, err
	}
	defer wipe(data)
	var out v1Session
	if json.Unmarshal(data, &out, json.RejectUnknownMembers(true)) != nil ||
		len(out.Token) == 0 || !validAccount(out.Account, out.ExpiresAt, out.Channels, c.now()) {
		wipe(out.Token)
		return nil, nil, failure(StageAuthenticate, CodeProtocolViolation, nil)
	}
	return Session(out.Token), out.Channels, nil
}

func (c *HTTPClient) currentEntitlements(ctx context.Context, token Session) ([]Channel, error) {
	if c.useV2 {
		if !validV2AccessToken(token) {
			return nil, failure(StageAuthenticate, CodeInvalidInput, nil)
		}
		if grants, ok := c.takeCurrentGrants(token); ok {
			return grants, nil
		}
		var out v2Me
		if err := (&HTTPV2Authenticator{cfg: HTTPV2AuthConfig{HTTP: c, Now: c.now}}).v2Request(ctx, http.MethodGet, "/v2/me", token, nil, 200, &out, false); err != nil {
			return nil, err
		}
		if !validV2Time(out.ExpiresAt, c.now()) || !validDiscordAccount(out.Account) || !validDeviceID(out.Device) || !validChannels(out.Grants) {
			return nil, failure(StageVerifyMetadata, CodeProtocolViolation, nil)
		}
		return append([]Channel(nil), out.Grants...), nil
	}
	data, err := c.v1Bytes(ctx, http.MethodGet, "/v1/me", token, nil, http.StatusOK, maxJSONBytes)
	if err != nil {
		return nil, err
	}
	defer wipe(data)
	var out v1Me
	if json.Unmarshal(data, &out, json.RejectUnknownMembers(true)) != nil || !validAccount(out.Account, out.ExpiresAt, out.Channels, c.now()) {
		return nil, failure(StageVerifyMetadata, CodeProtocolViolation, nil)
	}
	return out.Channels, nil
}

func (c *HTTPClient) Metadata(ctx context.Context, token Session, resource string) ([]byte, error) {
	if !v1Metadata.MatchString(resource) {
		return nil, failure(StageVerifyMetadata, CodeInvalidInput, nil)
	}
	limit := int64(MaxMetadataBytes)
	switch {
	case resource == "timestamp.json":
		limit = min(limit, policy.MaxTimestampBytes)
	case strings.HasSuffix(resource, ".root.json"):
		limit = min(limit, policy.MaxRootBytes)
	case strings.HasSuffix(resource, ".snapshot.json"):
		limit = min(limit, policy.MaxSnapshotBytes)
	default:
		limit = min(limit, policy.MaxTargetsBytes)
	}
	return c.v1Bytes(ctx, http.MethodGet, "/v1/releases/metadata/"+resource, token, nil, http.StatusOK, limit)
}

// AuthorizeTarget refreshes current entitlements. Consistent-snapshot
// references are bounded routing hints until the shell's S05 verifier checks
// the full chain. The artifact route repeats the authorization at transfer.
func (c *HTTPClient) AuthorizeTarget(ctx context.Context, token Session, ch Channel, name string) (Authorization, error) {
	if !validChannel(ch) || name != "" && !validTargetName(name) {
		return Authorization{}, failure(StageVerifyMetadata, CodeInvalidInput, nil)
	}
	entitlements, err := c.currentEntitlements(ctx, token)
	if err != nil {
		return Authorization{}, err
	}
	entitled := false
	for _, candidate := range entitlements {
		entitled = entitled || candidate == ch
	}
	if !entitled {
		return Authorization{}, failure(StageVerifyMetadata, CodeNotEntitled, nil)
	}
	timestamp, err := c.Metadata(ctx, token, "timestamp.json")
	if err != nil {
		return Authorization{}, err
	}
	snapshotName, err := metadataReference(timestamp, "snapshot")
	if err != nil {
		return Authorization{}, err
	}
	snapshot, err := c.Metadata(ctx, token, snapshotName)
	if err != nil {
		return Authorization{}, err
	}
	targetsName, err := metadataReference(snapshot, "targets")
	if err != nil {
		return Authorization{}, err
	}
	channelName, err := metadataReference(snapshot, string(ch))
	if err != nil {
		return Authorization{}, err
	}
	targets, err := c.Metadata(ctx, token, targetsName)
	if err != nil {
		return Authorization{}, err
	}
	channel, err := c.Metadata(ctx, token, channelName)
	if err != nil {
		return Authorization{}, err
	}
	if name == "" {
		name, err = singleTarget(channel, ch)
		if err != nil {
			return Authorization{}, err
		}
	}
	return Authorization{TargetName: name, Bundle: MetadataBundle{Timestamp: timestamp, Snapshot: snapshot, Targets: targets, Channel: channel}}, nil
}

func metadataReference(data []byte, role string) (string, error) {
	var doc struct {
		Signed struct {
			Meta map[string]struct {
				Version int64 `json:"version"`
			} `json:"meta"`
		} `json:"signed"`
	}
	if json.Unmarshal(data, &doc) != nil {
		return "", failure(StageVerifyMetadata, CodeMetadataInvalid, nil)
	}
	version := doc.Signed.Meta[role+".json"].Version
	if version < 1 || version > 9_999_999_999 {
		return "", failure(StageVerifyMetadata, CodeMetadataInvalid, nil)
	}
	return strconv.FormatInt(version, 10) + "." + role + ".json", nil
}

func singleTarget(data []byte, channel Channel) (string, error) {
	var doc struct {
		Signed struct {
			Targets map[string]struct{} `json:"targets"`
		} `json:"signed"`
	}
	if json.Unmarshal(data, &doc) != nil {
		return "", failure(StageVerifyMetadata, CodeMetadataInvalid, nil)
	}
	// S07 publishes a signed runtime target alongside its regular-target
	// assignment companion named <runtime-target>.assignment.json. Treat only
	// that exact pair as one selectable runtime; every other unexpected entry
	// or multiple runtime candidates remains ambiguous and fails closed.
	prefix := string(channel) + "/"
	candidates := make(map[string]struct{})
	companions := make([]string, 0)
	for key := range doc.Signed.Targets {
		name, ok := strings.CutPrefix(key, prefix)
		if !ok {
			return "", failure(StageVerifyMetadata, CodeNoTarget, nil)
		}
		if base, companion := strings.CutSuffix(name, ".assignment.json"); companion {
			if !validTargetName(base) {
				return "", failure(StageVerifyMetadata, CodeNoTarget, nil)
			}
			companions = append(companions, base)
			continue
		}
		if !validTargetName(name) {
			return "", failure(StageVerifyMetadata, CodeNoTarget, nil)
		}
		candidates[name] = struct{}{}
	}
	for _, base := range companions {
		if _, ok := candidates[base]; !ok {
			return "", failure(StageVerifyMetadata, CodeNoTarget, nil)
		}
	}
	if len(candidates) == 1 {
		for name := range candidates {
			return name, nil
		}
	}
	return "", failure(StageVerifyMetadata, CodeNoTarget, nil)
}

func (c *HTTPClient) Download(ctx context.Context, token Session, target string, size int64, dst io.Writer) error {
	if !validTargetName(target) || size < 1 || size > MaxTargetBytes || dst == nil {
		return failure(StageDownload, CodeInvalidInput, nil)
	}
	return c.v1(ctx, http.MethodGet, "/v1/releases/targets/"+target, token, nil, http.StatusOK, "application/octet-stream",
		func(resp *http.Response) error {
			if resp.ContentLength > size {
				return failure(StageDownload, CodeResponseTooLarge, nil)
			}
			if resp.ContentLength < 0 || resp.Header.Get("Content-Range") != "" {
				return failure(StageDownload, CodeProtocolViolation, nil)
			}
			if resp.ContentLength != size {
				return failure(StageDownload, CodeSizeMismatch, nil)
			}
			n, err := io.Copy(dst, io.LimitReader(resp.Body, size))
			var typed *Failure
			if errors.As(err, &typed) {
				return err
			}
			if err != nil || n != size {
				return failure(StageDownload, CodeTruncated, err)
			}
			return nil
		})
}

func (c *HTTPClient) Revoke(ctx context.Context, token Session) error {
	c.clearCurrentGrants()
	if c.useV2 {
		if !validV2AccessToken(token) {
			return failure(StageAuthenticate, CodeInvalidInput, nil)
		}
		status, h, data, err := (&HTTPV2Authenticator{cfg: HTTPV2AuthConfig{HTTP: c, Now: c.now}}).rawV2(ctx, http.MethodDelete, "/v2/sessions/current", token, nil, []int{http.StatusNoContent})
		defer wipe(data)
		if err != nil {
			return err
		}
		if status != http.StatusNoContent {
			return mapV2Error(status, h, data, false, false)
		}
		if len(data) != 0 || len(h.Values("Content-Type")) != 0 {
			return failure(StageAuthenticate, CodeProtocolViolation, nil)
		}
		return nil
	}
	return c.v1(ctx, http.MethodDelete, "/v1/sessions/current", token, nil, http.StatusNoContent, "", func(resp *http.Response) error {
		_, err := readBody(resp, 0)
		return err
	})
}

func validV2AccessToken(token Session) bool {
	if len(token) != 43 {
		return false
	}
	b, e := dec64(string(token), 32)
	wipe(b)
	return e == nil
}

func (c *HTTPClient) v1Bytes(ctx context.Context, method, path string, token Session, body io.Reader, status int, limit int64) ([]byte, error) {
	var data []byte
	err := c.v1(ctx, method, path, token, body, status, "application/json", func(resp *http.Response) error {
		var err error
		data, err = readBody(resp, limit)
		return err
	})
	return data, err
}

func (c *HTTPClient) v1(ctx context.Context, method, path string, token Session, body io.Reader,
	status int, media string, consume func(*http.Response) error) error {
	if method != http.MethodPost && !v1Token.Match(token) {
		return failure(StageAuthenticate, CodeInvalidInput, nil)
	}
	return c.exchange(ctx, method, path, token, body, func(resp *http.Response) error {
		id := resp.Header.Values("X-Request-ID")
		if len(id) != 1 || !v1RequestID.MatchString(id[0]) ||
			!oneHeader(resp, "Cache-Control", "no-store") || !oneHeader(resp, "X-Content-Type-Options", "nosniff") {
			return failure(StageAuthenticate, CodeProtocolViolation, nil)
		}
		if resp.StatusCode != status {
			return httpFailure(resp, id[0], method == http.MethodPost)
		}
		if media != "" && !hasMedia(resp, media) {
			return failure(StageAuthenticate, CodeProtocolViolation, nil)
		}
		return consume(resp)
	})
}

func oneHeader(resp *http.Response, name, value string) bool {
	values := resp.Header.Values(name)
	return len(values) == 1 && values[0] == value
}

func hasMedia(resp *http.Response, media string) bool {
	values := resp.Header.Values("Content-Type")
	if len(values) != 1 {
		return false
	}
	actual, params, err := mime.ParseMediaType(values[0])
	return err == nil && actual == media && (len(params) == 0 || actual == "application/json" && len(params) == 1 && strings.EqualFold(params["charset"], "utf-8"))
}

func httpFailure(resp *http.Response, requestID string, login bool) error {
	raw, err := readBody(resp, maxErrorBytes)
	if err != nil {
		return err
	}
	defer wipe(raw)
	var body struct {
		Code      string `json:"error"`
		RequestID string `json:"requestId"`
	}
	code := CodeUnexpectedStatus
	if hasMedia(resp, "application/json") && json.Unmarshal(raw, &body, json.RejectUnknownMembers(true)) == nil && body.RequestID == requestID {
		switch {
		case login && resp.StatusCode == 401 && body.Code == "invalid_credentials":
			code = CodeAuthentication
		case !login && resp.StatusCode == 401 && body.Code == "unauthenticated" && oneHeader(resp, "WWW-Authenticate", "Bearer"):
			code = CodeSessionExpired
		case resp.StatusCode == 403 && body.Code == "forbidden":
			code = CodeNotEntitled
		case resp.StatusCode == 429 && body.Code == "rate_limited" && validRetryAfter(resp):
			code = CodeRateLimited
		case resp.StatusCode == 503 && body.Code == "not_ready" && validRetryAfter(resp):
			code = CodeUnavailable
		}
	}
	return failure(StageAuthenticate, code, nil)
}

func validRetryAfter(resp *http.Response) bool {
	values := resp.Header.Values("Retry-After")
	if len(values) != 1 {
		return false
	}
	n, err := strconv.Atoi(values[0])
	return err == nil && n >= 1 && n <= 3600 && strconv.Itoa(n) == values[0]
}

func splitV1Credentials(data []byte) ([]byte, []byte, error) {
	invalid := failure(StageAuthenticate, CodeProtocolViolation, nil)
	if len(data) < 5 {
		return nil, nil, invalid
	}
	n := int(data[0])
	if n < 1 || n > 64 || len(data) < n+4 {
		return nil, nil, invalid
	}
	user := data[1 : 1+n]
	size := int(data[1+n]) | int(data[2+n])<<8
	password := data[3+n:]
	if size != len(password) || size > 1024 || !v1Account.Match(user) || !utf8.Valid(password) {
		return nil, nil, invalid
	}
	return user, password, nil
}
