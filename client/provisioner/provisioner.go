// Package provisioner implements the transport-neutral provider side of the
// standalone startup contract. It contains no UI or process-launch operation.
package provisioner

import (
	"context"
	"crypto/rand"
	"encoding/hex"
	"errors"
	"io"
	"path/filepath"
	"strings"
	"sync"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
)

const (
	MaxAttempt       = 2 * time.Minute
	MaxArtifactBytes = 128 * 1024 * 1024
	HandoffLifetime  = 60 * time.Second
)

type Channel = policy.Channel

const (
	Stable = policy.Stable
	Beta   = policy.Beta
	Dev    = policy.Dev
)

type Stage uint8

const (
	StageAuthenticate   Stage = 2
	StageVerifyMetadata Stage = 4
	StageDownload       Stage = 5
	StageVerifyArtifact Stage = 6
	StageCancelled      Stage = 9
)

// Code values match contracts/startup/STARTUP_V1.md and are stable on the UI
// boundary. Detail strings and underlying errors must never be serialized.
type ErrorCode uint16

const (
	CodeProtocolViolation ErrorCode = 101
	CodeInvalidInput      ErrorCode = 201
	CodeAuthentication    ErrorCode = 301
	CodeSessionExpired    ErrorCode = 302
	CodeNotEntitled       ErrorCode = 401
	CodeNetwork           ErrorCode = 501
	CodeTLSIdentity       ErrorCode = 502
	CodeTimeout           ErrorCode = 503
	CodeRedirectRefused   ErrorCode = 504
	CodeResponseTooLarge  ErrorCode = 505
	CodeTruncated         ErrorCode = 506
	CodeRateLimited       ErrorCode = 601
	CodeUnavailable       ErrorCode = 602
	CodeUnexpectedStatus  ErrorCode = 603
	CodeMetadataInvalid   ErrorCode = 701
	CodeMetadataExpired   ErrorCode = 702
	CodeRollback          ErrorCode = 703
	CodeNoTarget          ErrorCode = 704
	CodeSizeMismatch      ErrorCode = 801
	CodeDigestMismatch    ErrorCode = 802
	CodeStaging           ErrorCode = 803
	CodeCancelled         ErrorCode = 901
	CodeAlreadyRunning    ErrorCode = 902
	CodeStartFailed       ErrorCode = 903
	CodeReadinessTimeout  ErrorCode = 904
	CodeInternal          ErrorCode = 1001
)

type Failure struct {
	Code               ErrorCode
	Retryable          bool
	Stage              Stage
	cause              error
	refreshUncommitted bool
	// sessionEstablished marks a failure reported after a refresh successor was
	// already committed, so it is a typed post-rotation outcome (e.g. a
	// protected /v2/me 302), never an ambiguous rotation mapped to 301.
	sessionEstablished bool
	// refreshClearPending marks a failed owned refresh-store clear. It fences
	// admission and suppresses CANCELLED until retirement is proven.
	refreshClearPending bool
}

func (f *Failure) Error() string { return "provisioning failed" }
func (f *Failure) Unwrap() error { return f.cause }

func retryable(code ErrorCode) bool {
	switch code {
	case CodeAuthentication, CodeSessionExpired, CodeRateLimited, CodeNetwork, CodeTimeout, CodeTruncated, CodeUnavailable,
		CodeSizeMismatch, CodeDigestMismatch, CodeStaging, CodeCancelled,
		CodeStartFailed, CodeReadinessTimeout:
		return true
	default:
		return false
	}
}

func failure(stage Stage, code ErrorCode, cause error) *Failure {
	return &Failure{Code: code, Retryable: retryable(code), Stage: stage, cause: cause}
}

type EventKind uint8

const (
	EventState EventKind = iota + 1
	EventEntitlements
	EventProgress
	EventReady
)

type Event struct {
	Generation uint32
	Kind       EventKind
	Stage      Stage
	Done       uint64
	Total      uint64
	Channels   []Channel
	Ready      *Ready
}

type DeviceCredential []byte

// Session is opaque short-lived service authorization. The coordinator owns
// and wipes returned buffers. Services must honor the context and must not
// retain borrowed credentials, sessions, or transfer writers.
type Session []byte

type DeviceAuthenticator interface {
	Authenticate(context.Context, DeviceCredential) (Session, []Channel, error)
}

// AuthenticationCommitCleaner retires persisted refresh material when an
// authenticator issued a session that the coordinator could not publish.
type AuthenticationCommitCleaner interface{ AuthenticationCommitFailed(context.Context) error }

type SessionService interface {
	AuthorizeTarget(context.Context, Session, Channel, string) (Authorization, error)
	Download(context.Context, Session, string, int64, io.Writer) error
	Revoke(context.Context, Session) error
}

type Authorization struct {
	TargetName string
	Bundle     MetadataBundle
}

type MetadataBundle struct{ Root, Timestamp, Snapshot, Targets, Channel []byte }

// Events is a bounded mailbox. A slow observer cannot block provisioning.
// Intermediate progress may be dropped; exhaustion on other messages fails
// the generation closed. A mailbox belongs to one generation.
type Events struct{ queue chan Event }

func NewEvents() *Events { return &Events{queue: make(chan Event, 16)} }
func (e *Events) Receive() <-chan Event {
	if e == nil {
		return nil
	}
	return e.queue
}

func (e *Events) publish(event Event) error {
	if e == nil {
		return nil
	}
	if event.Kind == EventProgress && len(e.queue) >= cap(e.queue)-4 {
		return nil
	}
	select {
	case e.queue <- event:
		return nil
	default:
		return failure(event.Stage, CodeProtocolViolation, errors.New("event queue full"))
	}
}

type Ready struct {
	ProfileID           uint32
	Channel             Channel
	Size                uint64
	SHA256              [32]byte
	Nonce               [16]byte
	ValidFor            time.Duration
	SignedExpiryUnixMS  uint64
	MonotonicDeadlineMS uint64
	PublicationAnchorMS uint64
}

func (r Ready) Valid() bool {
	return r.ProfileID == 1 && validChannel(r.Channel) && r.Size > 0 && r.Size <= MaxArtifactBytes &&
		r.SHA256 != [32]byte{} && r.Nonce != [16]byte{} && r.ValidFor >= time.Millisecond && r.ValidFor <= HandoffLifetime
}
func (r Ready) Digest() string { return hex.EncodeToString(r.SHA256[:]) }

type operation struct {
	generation uint32
	cancel     context.CancelFunc
	done       chan struct{}
	terminal   bool
	cleaner    AuthenticationCommitCleaner
	pipe       *pipeRun
}

type closeRun struct {
	done chan struct{}
	err  error
}

type refreshClearRun struct {
	done chan struct{}
	err  error
}

// A Pipe run owns publication and staging custody until the actor and every
// callback it started have retired. Closing the stream fences new traffic.
type pipeRun struct {
	stop context.CancelFunc
	done chan struct{}
}

type refreshRetirement struct {
	generation  uint32
	owner       AuthenticationCommitCleaner
	unpublished bool
}

var errLeaseHeld = errors.New("standalone profile already in use")

type Coordinator struct {
	service  SessionService
	auth     DeviceAuthenticator
	verifier TargetVerifier
	host     policy.Host
	root     string
	now      func() time.Time
	timeout  time.Duration
	fixture  bool

	mu           sync.Mutex
	active       *operation
	last         uint32
	closed       bool
	session      Session
	channels     []Channel
	lease        func() error
	staged       *stagedFile
	closeRun     *closeRun
	pipe         *pipeRun
	refresh      *refreshRetirement
	refreshClear *refreshClearRun
}

// New binds the approved standalone shell configuration to S05. The service
// contributes only untrusted metadata and target bytes.
func New(service SessionService, auth DeviceAuthenticator, trust ShellTrust) (*Coordinator, error) {
	if transport, ok := service.(*HTTPClient); ok && (transport == nil || transport.origin == nil || transport.origin.Scheme != "https") {
		return nil, failure(StageAuthenticate, CodeTLSIdentity, nil)
	}
	if trust.Store.Clock == nil || !trust.Store.ClockPolicy.Valid() || !filepath.IsAbs(trust.Store.Path) ||
		!filepath.IsAbs(trust.StagingRoot) || !trust.Root.Valid(policy.MaxRootBytes) ||
		int64(len(trust.RootBytes)) != trust.Root.Length || policy.Digest(trust.RootBytes) != trust.Root.SHA256 ||
		trust.Host.Environment != policy.Local && trust.Host.Environment != policy.Test && trust.Host.Environment != policy.Staging ||
		trust.Host.Profile != "standalone-dev-windows-x64" || trust.Host.OSBuild < 22000 ||
		trust.Host.ABIMajor != 1 || trust.Host.ABIMinor < 0 || trust.Host.ABIMinor > 65535 {
		return nil, failure(StageAuthenticate, CodeInvalidInput, errors.New("invalid shell trust configuration"))
	}
	checkedNow := func() (time.Time, error) { return checkedTrustNow(trust.Store) }
	if v2, ok := auth.(*HTTPV2Authenticator); ok {
		transport, sameTransport := service.(*HTTPClient)
		if !sameTransport || transport == nil || v2 == nil || transport != v2.cfg.HTTP || !transport.useV2 {
			return nil, failure(StageAuthenticate, CodeTLSIdentity, errors.New("V2 authentication and delivery must share one enrolled transport"))
		}
		// Authenticator construction can precede New. Rebind its own expiry
		// clock at composition to a checked sample that includes the durable
		// trusted-time floor. Raw wall-clock samples are never used for expiry.
		v2.cfg.TrustedNow = checkedNow
	}
	if transport, ok := service.(*HTTPClient); ok {
		// HTTP-facing expiry checks use the same durable floor as release policy.
		transport.now = func() time.Time {
			now, err := checkedTrustNow(trust.Store)
			if err != nil {
				return time.Time{}
			}
			return now
		}
	}
	v := releaseVerifier{root: trust.Root, rootBytes: append([]byte(nil), trust.RootBytes...), store: trust.Store}
	return newCoordinator(service, auth, v, trust.Host, trust.StagingRoot, trust.Store.Clock.Now)
}

// NewFixture exposes synthetic trust for owned tests. No launch accepts a
// result from this constructor or any other provider API.
func NewFixture(service SessionService, auth DeviceAuthenticator, verifier TargetVerifier, host policy.Host, tempParent string, now func() time.Time) (*Coordinator, error) {
	c, err := newCoordinator(service, auth, verifier, host, tempParent, now)
	if err == nil {
		c.fixture = true
	}
	return c, err
}

func newCoordinator(service SessionService, auth DeviceAuthenticator, verifier TargetVerifier, host policy.Host, tempParent string, now func() time.Time) (*Coordinator, error) {
	if service == nil || verifier == nil || !filepath.IsAbs(tempParent) || now == nil {
		return nil, failure(StageAuthenticate, CodeInvalidInput, errors.New("invalid configuration"))
	}
	return &Coordinator{service: service, auth: auth, verifier: verifier, host: host, root: filepath.Clean(tempParent),
		now: now, timeout: MaxAttempt}, nil
}

const MaxDeviceCredential = 2048

// Authenticate clears the caller's buffer immediately. The worker retains its
// own bounded copy and admission until authentication returns and has drained.
func (c *Coordinator) Authenticate(ctx context.Context, generation uint32, credential DeviceCredential, events *Events) ([]Channel, error) {
	defer wipe(credential)
	if c.auth == nil || len(credential) == 0 || len(credential) > MaxDeviceCredential {
		return nil, failure(StageAuthenticate, CodeInvalidInput, errors.New("device authentication unavailable"))
	}
	owned := append(DeviceCredential(nil), credential...)
	wipe(credential)
	cleaner, _ := c.auth.(AuthenticationCommitCleaner)
	return c.authenticate(ctx, generation, owned, c.auth.Authenticate, cleaner, events, nil)
}

func checkedTrustNow(store policy.Store) (time.Time, error) {
	if store.Clock == nil || !store.ClockPolicy.Valid() {
		return time.Time{}, policy.ErrClock
	}
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	state, err := store.Snapshot(ctx)
	if err != nil {
		return time.Time{}, err
	}
	return store.ClockPolicy.Check(store.Clock.Now(), state.LastTrustedNano)
}

type authFunc func(context.Context, DeviceCredential) (Session, []Channel, error)

func (c *Coordinator) authenticate(parent context.Context, generation uint32, owned DeviceCredential, auth authFunc, cleaner AuthenticationCommitCleaner, events *Events, pipe *pipeRun) ([]Channel, error) {
	ctx, op, err := c.begin(parent, generation, pipe)
	if err != nil {
		wipe(owned)
		return nil, err
	}
	op.cleaner = cleaner
	type result struct {
		channels []Channel
		err      error
	}
	results := make(chan result, 1)
	go func() {
		defer c.finish(op)
		defer wipe(owned)
		out := result{}
		prev := c.takeSession()
		out.err = c.revoke(prev)
		if out.err != nil {
			results <- out
			return
		}
		token, channels, err := auth(ctx, owned)
		wipe(owned)
		out.err = c.commitAuth(ctx, op, token, channels, err, events)
		if out.err == nil {
			out.channels = append([]Channel(nil), channels...)
		} else {
			out.err = errors.Join(out.err, c.revoke(token))
			if len(token) != 0 && op.cleaner != nil {
				cleanup, stop := context.WithTimeout(context.Background(), 2*time.Second)
				clearErr := op.cleaner.AuthenticationCommitFailed(cleanup)
				stop()
				if clearErr != nil {
					out.err = markRefreshClearPending(errors.Join(out.err, clearErr))
					c.mu.Lock()
					c.refresh = &refreshRetirement{generation: op.generation, owner: op.cleaner}
					c.mu.Unlock()
				}
			}
		}
		results <- out
	}()
	select {
	case out := <-results:
		// Completion includes deferred worker cleanup and admission release.
		<-op.done
		if out.err != nil {
			return nil, out.err
		}
		return out.channels, nil
	case <-ctx.Done():
		select {
		case out := <-results:
			<-op.done
			return out.channels, out.err
		default:
		}
		// A committed result won the race and has no further external work.
		c.mu.Lock()
		committed := op.terminal
		c.mu.Unlock()
		if committed {
			out := <-results
			<-op.done
			return out.channels, out.err
		}
		return nil, classify(StageAuthenticate, ctx.Err())
	}
}

func (c *Coordinator) commitAuth(ctx context.Context, op *operation, token Session, channels []Channel, err error, events *Events) error {
	c.mu.Lock()
	defer c.mu.Unlock()
	if err != nil {
		f := classify(StageAuthenticate, err)
		var orig *Failure
		if errors.As(err, &orig) && orig.refreshClearPending {
			f.refreshClearPending = true
			c.refresh = &refreshRetirement{generation: op.generation, owner: op.cleaner}
		}
		return f
	}
	if ctx.Err() != nil {
		return classify(StageAuthenticate, ctx.Err())
	}
	if c.closed || c.active != op {
		return failure(StageCancelled, CodeCancelled, nil)
	}
	if len(token) == 0 || len(token) > 4096 || !validChannels(channels) {
		return failure(StageAuthenticate, CodeProtocolViolation, errors.New("invalid session response"))
	}
	if err := events.publish(Event{Generation: op.generation, Kind: EventEntitlements, Channels: append([]Channel(nil), channels...)}); err != nil {
		return err
	}
	c.session, c.channels = token, append([]Channel(nil), channels...)
	if op.pipe != nil && op.cleaner != nil {
		c.refresh = &refreshRetirement{generation: op.generation, owner: op.cleaner, unpublished: true}
	}
	op.terminal = true
	return nil
}

// Provision selects a requested target, or the single eligible channel
// candidate for V1's channel-only selection. Every call needs a new session.
func (c *Coordinator) Provision(parent context.Context, generation uint32, channel Channel, target string, events *Events) (artifact *StagedArtifact, err error) {
	return c.provision(parent, generation, channel, target, false, events, nil)
}

// ProvisionV2 applies the stronger V2 applicability gate. V1 remains a frozen
// compatibility fixture and keeps its original TUF-only publication behavior.
func (c *Coordinator) ProvisionV2(parent context.Context, generation uint32, channel Channel, target string, events *Events) (*StagedArtifact, error) {
	return c.provision(parent, generation, channel, target, true, events, nil)
}

func (c *Coordinator) provision(parent context.Context, generation uint32, channel Channel, target string, requireApplicability bool, events *Events, pipe *pipeRun) (artifact *StagedArtifact, err error) {
	if !validChannel(channel) || target != "" && !validTargetName(target) {
		return nil, failure(StageVerifyMetadata, CodeInvalidInput, errors.New("invalid selection"))
	}
	ctx, op, err := c.begin(parent, generation, pipe)
	if err != nil {
		return nil, err
	}
	defer c.finish(op)
	c.mu.Lock()
	entitled := false
	for _, candidate := range c.channels {
		entitled = entitled || candidate == channel
	}
	session := c.session
	c.session, c.channels = nil, nil
	c.mu.Unlock()
	defer func() { err = errors.Join(err, c.revoke(session)) }()
	if len(session) == 0 {
		return nil, failure(StageAuthenticate, CodeSessionExpired, nil)
	}
	if !entitled {
		return nil, failure(StageVerifyMetadata, CodeNotEntitled, nil)
	}

	publish := func(stage Stage) error {
		if err := ctx.Err(); err != nil {
			return classify(stage, err)
		}
		return events.publish(Event{Generation: generation, Kind: EventState, Stage: stage})
	}
	if err = publish(StageVerifyMetadata); err != nil {
		return nil, err
	}
	authz, err := c.service.AuthorizeTarget(ctx, session, channel, target)
	if err != nil {
		return nil, classify(StageVerifyMetadata, err)
	}
	if !validTargetName(authz.TargetName) || target != "" && authz.TargetName != target {
		return nil, failure(StageVerifyMetadata, CodeProtocolViolation, errors.New("authorization binding mismatch"))
	}
	host := c.host
	host.Channel = channel
	verified, err := c.verifier.Verify(ctx, VerificationRequest{TargetName: authz.TargetName, Bundle: authz.Bundle, Host: host, Now: c.now(), RequireApplicability: requireApplicability})
	if err != nil {
		return nil, releaseFailure(err)
	}
	if verified == nil {
		return nil, releaseFailure(policy.ErrInvalid)
	}
	id := verified.TargetIdentity()
	digest, err := hex.DecodeString(id.SHA256)
	if err != nil || len(digest) != 32 || id.Name != authz.TargetName || !strings.HasPrefix(id.Name, id.SHA256+".") ||
		verified.TargetChannel() != channel || id.Length < 1 || id.Length > MaxArtifactBytes {
		return nil, releaseFailure(policy.ErrInvalid)
	}
	if err = policy.CheckExpiry(c.now(), verified.ExpiresAt()); err != nil {
		return nil, releaseFailure(err)
	}
	if err = publish(StageDownload); err != nil {
		return nil, err
	}

	staged, err := createStageFunc(ctx, c.root, id.SHA256)
	if staged != nil {
		c.mu.Lock()
		c.staged = staged
		c.mu.Unlock()
		defer func() {
			if artifact == nil {
				err = errors.Join(err, c.closeStage(staged))
			}
		}()
	}
	if err != nil {
		return nil, failure(StageDownload, CodeStaging, err)
	}
	transfer := &boundedWriter{w: staged.file, limit: id.Length, events: events, generation: generation, ctx: ctx}
	downloadErr := c.service.Download(ctx, session, id.Name, id.Length, transfer)
	count, writeErr := transfer.finish()
	if writeErr != nil {
		return nil, classify(StageDownload, writeErr)
	}
	if downloadErr != nil {
		return nil, classify(StageDownload, downloadErr)
	}
	if count != id.Length {
		return nil, failure(StageVerifyArtifact, CodeSizeMismatch, nil)
	}
	if err = publish(StageVerifyArtifact); err != nil {
		return nil, err
	}
	data, err := staged.read(id.Length)
	if err != nil {
		return nil, classify(StageVerifyArtifact, err)
	}
	if policy.Digest(data) != id.SHA256 || verified.VerifyPayload(data) != nil {
		wipe(data)
		return nil, failure(StageVerifyArtifact, CodeDigestMismatch, nil)
	}
	wipe(data)
	if err := staged.seal(); err != nil {
		return nil, failure(StageVerifyArtifact, CodeStaging, err)
	}
	sealedData, err := staged.read(id.Length)
	if err != nil {
		return nil, classify(StageVerifyArtifact, err)
	}
	sealedDigest := policy.Digest(sealedData)
	wipe(sealedData)
	if sealedDigest != id.SHA256 {
		return nil, failure(StageVerifyArtifact, CodeDigestMismatch, nil)
	}
	if err := ctx.Err(); err != nil {
		return nil, classify(StageVerifyArtifact, err)
	}
	effective, err := verified.Commit(ctx)
	if err != nil {
		return nil, releaseFailure(err)
	}

	// Retire secrets before publication. A revoke failure remains observable
	// and cannot produce an artifact success alongside a failed return.
	err = c.revoke(session)
	session = nil
	if err != nil {
		return nil, err
	}
	return c.commitReady(ctx, op, staged, id.Length, [32]byte(digest), channel, verified, effective, requireApplicability, events)
}

func (c *Coordinator) commitReady(ctx context.Context, op *operation, staged *stagedFile, size int64, digest [32]byte,
	channel Channel, verified VerifiedTarget, effective time.Time, requireApplicability bool, events *Events) (*StagedArtifact, error) {
	var nonce [16]byte
	if _, err := rand.Read(nonce[:]); err != nil {
		return nil, failure(StageVerifyArtifact, CodeInternal, err)
	}
	if ctx.Err() != nil {
		return nil, classify(StageVerifyArtifact, ctx.Err())
	}
	now := c.now()
	// V2 carries the earliest authenticated applicability and TUF expiries. V1's
	// frozen fixture has no applicability field and retains its original path.
	app, ok := verified.(ApplicabilityTarget)
	if requireApplicability && (!ok || app.ApplicabilityExpiresAt().IsZero()) {
		return nil, failure(StageVerifyArtifact, CodeMetadataInvalid, errors.New("release lacks authenticated applicability expiry"))
	}
	if requireApplicability && (app.ApplicabilityIdentity() != verified.TargetIdentity() || app.ApplicabilityChannel() != channel) {
		return nil, failure(StageVerifyArtifact, CodeMetadataInvalid, errors.New("applicability binding mismatch"))
	}
	expires := verified.ExpiresAt()
	if ok && !app.ApplicabilityExpiresAt().IsZero() && app.ApplicabilityExpiresAt().Before(expires) {
		expires = app.ApplicabilityExpiresAt()
	}
	if !now.Before(expires) {
		return nil, releaseFailure(policy.ErrExpired)
	}
	var revalidate func(context.Context, time.Time) error
	if current, ok := verified.(CurrentTarget); ok {
		revalidate = current.Revalidate
		if err := revalidate(ctx, now); err != nil {
			return nil, releaseFailure(err)
		}
	} else if _, production := c.verifier.(releaseVerifier); production {
		return nil, failure(StageVerifyArtifact, CodeRollback, errors.New("production target cannot be revalidated"))
	}
	if effective.Before(now) {
		effective = now
	}
	validFor := min(HandoffLifetime, expires.Sub(effective)).Truncate(time.Millisecond)
	if validFor < time.Millisecond {
		return nil, releaseFailure(policy.ErrExpired)
	}
	r := Ready{ProfileID: 1, Channel: channel, Size: uint64(size), SHA256: digest, Nonce: nonce, ValidFor: validFor,
		SignedExpiryUnixMS: uint64(expires.UnixMilli())}
	staged.mu.Lock()
	staged.ready, staged.now, staged.readyAt, staged.expires = r, c.now, now, expires
	staged.revalidate = revalidate
	staged.mu.Unlock()
	c.mu.Lock()
	defer c.mu.Unlock()
	if ctx.Err() != nil || c.closed || c.active != op || !c.now().Before(expires) {
		return nil, failure(StageVerifyArtifact, CodeStartFailed, nil)
	}
	public := r
	if err := events.publish(Event{Generation: op.generation, Kind: EventReady, Stage: StageVerifyArtifact,
		Done: r.Size, Total: r.Size, Ready: &public}); err != nil {
		return nil, err
	}
	op.terminal = true
	return &StagedArtifact{state: staged, owner: c}, nil
}

func (c *Coordinator) begin(parent context.Context, generation uint32, pipe *pipeRun) (context.Context, *operation, error) {
	stage := StageAuthenticate
	if parent == nil || generation == 0 {
		return nil, nil, failure(stage, CodeInvalidInput, nil)
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.closed {
		return nil, nil, failure(stage, CodeCancelled, nil)
	}
	if c.pipe != pipe {
		return nil, nil, failure(stage, CodeAlreadyRunning, nil)
	}
	if c.refresh != nil {
		return nil, nil, failure(StageAuthenticate, CodeStaging, errors.New("refresh credential retirement pending"))
	}
	if generation <= c.last {
		return nil, nil, failure(stage, CodeProtocolViolation, nil)
	}
	if c.active != nil || c.staged != nil {
		return nil, nil, failure(stage, CodeAlreadyRunning, nil)
	}
	if err := parent.Err(); err != nil {
		return nil, nil, classify(stage, err)
	}
	if c.lease == nil {
		release, err := acquireLease(c.root, c.fixture)
		if errors.Is(err, errLeaseHeld) {
			return nil, nil, failure(stage, CodeAlreadyRunning, err)
		}
		if err != nil {
			return nil, nil, failure(stage, CodeStaging, err)
		}
		c.lease = release
	}
	ctx, cancel := context.WithTimeout(parent, c.timeout)
	op := &operation{generation: generation, cancel: cancel, done: make(chan struct{}), pipe: pipe}
	c.active, c.last = op, generation
	return ctx, op, nil
}

func (c *Coordinator) finish(op *operation) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.active = nil
	c.releaseIdle()
	close(op.done)
	op.cancel()
}

func (c *Coordinator) bindPipe(pipe *pipeRun) error {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.closed || c.pipe != nil || c.active != nil || c.staged != nil || c.session != nil || c.refresh != nil {
		return failure(StageAuthenticate, CodeAlreadyRunning, nil)
	}
	c.pipe = pipe
	return nil
}

// admitPipeWrite linearizes publication admission against Close. The actor
// retains custody for an admitted write until the stream and actor retire.
func (c *Coordinator) admitPipeWrite(pipe *pipeRun, generation uint32) bool {
	c.mu.Lock()
	defer c.mu.Unlock()
	return !c.closed && c.pipe == pipe && c.last == generation
}

// Only the Pipe actor can clear this obligation, after a complete frame write.
// Close joins the actor before inspecting the obligation.
func (c *Coordinator) publishedEntitlements(generation uint32) {
	c.mu.Lock()
	if c.refresh != nil && c.refresh.unpublished && c.refresh.generation == generation {
		c.refresh = nil
	}
	c.mu.Unlock()
}

func (c *Coordinator) releaseIdle() {
	if c.active == nil && c.staged == nil && c.session == nil && c.refresh == nil && c.lease != nil {
		_ = c.lease()
		c.lease = nil
	}
}

func (c *Coordinator) takeSession() Session {
	c.mu.Lock()
	defer c.mu.Unlock()
	token := c.session
	c.session, c.channels = nil, nil
	return token
}

func (c *Coordinator) revoke(token Session) error {
	return c.revokeWithin(context.Background(), token)
}

func (c *Coordinator) revokeWithin(parent context.Context, token Session) error {
	if len(token) == 0 {
		return nil
	}
	defer wipe(token)
	ctx, stop := context.WithTimeout(parent, 2*time.Second)
	defer stop()
	if err := c.service.Revoke(ctx, token); err != nil {
		return classify(StageCancelled, err)
	}
	return nil
}

// clearRefresh settles a failed clear or a session whose entitlements were
// never published. Concurrent callers join the one store operation.
func (c *Coordinator) clearRefresh(ctx context.Context) error {
	c.mu.Lock()
	if c.refresh == nil {
		c.mu.Unlock()
		return nil
	}
	if run := c.refreshClear; run != nil {
		c.mu.Unlock()
		select {
		case <-run.done:
			return run.err
		case <-ctx.Done():
			return ctx.Err()
		}
	}
	cleaner := c.refresh.owner
	if cleaner == nil {
		c.mu.Unlock()
		return failure(StageCancelled, CodeStaging, errors.New("refresh credential cleaner unavailable"))
	}
	run := &refreshClearRun{done: make(chan struct{})}
	c.refreshClear = run
	c.mu.Unlock()
	ctx, stop := context.WithTimeout(ctx, 2*time.Second)
	defer stop()
	run.err = cleaner.AuthenticationCommitFailed(ctx)
	c.mu.Lock()
	if run.err == nil {
		c.refresh = nil
	}
	c.refreshClear = nil
	close(run.done)
	c.mu.Unlock()
	return run.err
}

// Cancel signals only the live generation. The worker owns cleanup and
// acknowledgement. A caller that already dropped the generation discards Ready.
func (c *Coordinator) Cancel(generation uint32) {
	c.mu.Lock()
	if op := c.active; op != nil && op.generation == generation && !op.terminal {
		op.cancel()
	}
	c.mu.Unlock()
}

// The serial adapter calls this after cancelling its worker and retiring any
// custody callback. Authentication may return before its job unwinds.
func (c *Coordinator) settleCancellation(ctx context.Context, generation uint32, artifact *StagedArtifact) error {
	bounded, stop := context.WithTimeout(ctx, 3*time.Second)
	defer stop()
	c.mu.Lock()
	op := c.active
	c.mu.Unlock()
	if op != nil && op.generation == generation {
		select {
		case <-op.done:
		case <-bounded.Done():
			return bounded.Err()
		}
	}
	if err := bounded.Err(); err != nil {
		return err
	}
	err := c.revokeWithin(bounded, c.takeSession())
	// Retry owned refresh-material cleanup so a session-expired outcome that
	// left refresh material behind cannot acknowledge CANCELLED.
	err = errors.Join(err, c.clearRefresh(bounded))
	// Settle the coordinator's actual staging custody. A nil artifact must not
	// mask a stage that a failed cleanup left pinned behind the coordinator.
	c.mu.Lock()
	staged := c.staged
	c.mu.Unlock()
	if staged != nil {
		err = errors.Join(err, c.closeStage(staged))
	} else if artifact != nil {
		err = errors.Join(err, artifact.Close())
	}
	c.mu.Lock()
	c.releaseIdle()
	c.mu.Unlock()
	return err
}

// Close fences admission immediately. On timeout, the worker retains its
// resources and lease until it quiesces. A failed cleanup can be retried.
func (c *Coordinator) Close(ctx context.Context) error {
	if ctx == nil {
		return failure(StageCancelled, CodeInvalidInput, nil)
	}
	bounded, stop := context.WithTimeout(ctx, 3*time.Second)
	defer stop()
	c.mu.Lock()
	c.closed = true
	if c.closeRun == nil {
		c.closeRun = &closeRun{done: make(chan struct{})}
		op := c.active
		if op != nil && !op.terminal {
			op.cancel()
		}
		pipe := c.pipe
		if pipe != nil {
			pipe.stop()
		}
		go c.drain(op, pipe, c.closeRun)
	}
	run := c.closeRun
	c.mu.Unlock()
	select {
	case <-run.done:
		return run.err
	case <-bounded.Done():
		return classify(StageCancelled, bounded.Err())
	}
}

func (c *Coordinator) drain(op *operation, pipe *pipeRun, run *closeRun) {
	if pipe != nil {
		<-pipe.done
	}
	if op != nil {
		<-op.done
	}
	err := c.revoke(c.takeSession())
	err = errors.Join(err, c.clearRefresh(context.Background()))
	c.mu.Lock()
	staged := c.staged
	c.mu.Unlock()
	err = errors.Join(err, c.closeStage(staged))
	c.mu.Lock()
	run.err = err
	c.releaseIdle()
	close(run.done)
	if err != nil {
		c.closeRun = nil
	}
	c.mu.Unlock()
}

// CleanupFailure is reported independently of the triggering failure.
type CleanupFailure struct{ Err error }

func (e *CleanupFailure) Error() string { return "transient staging cleanup failed" }

func (c *Coordinator) closeStage(s *stagedFile) error {
	if s == nil {
		return nil
	}
	if err := s.close(); err != nil {
		return &CleanupFailure{Err: err}
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.staged == s {
		c.staged = nil
	}
	c.releaseIdle()
	return nil
}

type boundedWriter struct {
	mu           sync.Mutex
	w            io.Writer
	limit, count int64
	events       *Events
	generation   uint32
	ctx          context.Context
	err          error
	finished     bool
	nextProgress int64
}

func (w *boundedWriter) Write(p []byte) (int, error) {
	w.mu.Lock()
	defer w.mu.Unlock()
	if w.finished {
		return 0, io.ErrClosedPipe
	}
	if w.err != nil {
		return 0, w.err
	}
	if err := w.ctx.Err(); err != nil {
		w.err = err
		return 0, err
	}
	if int64(len(p)) > w.limit-w.count {
		w.err = failure(StageDownload, CodeResponseTooLarge, nil)
		return 0, w.err
	}
	n, err := w.w.Write(p)
	w.count += int64(n)
	if err == nil && n != len(p) {
		err = io.ErrShortWrite
	}
	if err != nil {
		w.err = failure(StageDownload, CodeStaging, err)
		return n, w.err
	}
	// At most 128 progress frames per generation, regardless of how finely the
	// transport chunks a valid 128 MiB transfer. Control frames retain room in
	// the shared pipe frame budget.
	step := (w.limit + 127) / 128
	if step < 1 {
		step = 1
	}
	if w.nextProgress == 0 {
		w.nextProgress = step
	}
	if n > 0 && (w.count == w.limit || w.count >= w.nextProgress) {
		w.err = w.events.publish(Event{Generation: w.generation, Kind: EventProgress, Stage: StageDownload, Done: uint64(w.count), Total: uint64(w.limit)})
		w.nextProgress = (w.count/step + 1) * step
	}
	return n, w.err
}

func (w *boundedWriter) finish() (int64, error) {
	w.mu.Lock()
	defer w.mu.Unlock()
	w.finished = true
	return w.count, w.err
}

func classify(stage Stage, err error) *Failure {
	if errors.Is(err, context.Canceled) {
		return failure(StageCancelled, CodeCancelled, err)
	}
	if errors.Is(err, context.DeadlineExceeded) {
		return failure(stage, CodeTimeout, err)
	}
	var f *Failure
	if errors.As(err, &f) {
		return failure(stage, f.Code, f.cause)
	}
	return failure(stage, CodeUnavailable, err)
}

func validChannels(channels []Channel) bool {
	order := map[Channel]int{Stable: 1, Beta: 2, Dev: 3}
	last := 0
	for _, ch := range channels {
		if order[ch] <= last {
			return false
		}
		last = order[ch]
	}
	return true
}

func validChannel(ch Channel) bool { return ch == Stable || ch == Beta || ch == Dev }
func wipe(b []byte)                { clear(b) }
