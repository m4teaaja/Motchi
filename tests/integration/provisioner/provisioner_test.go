package provisioner_test

import (
	"context"
	"errors"
	"io"
	"os"
	"path/filepath"
	"testing"
	"time"

	"github.com/m4teaaja/Motchi/client/provisioner"
	policy "github.com/m4teaaja/Motchi/release/policy"
)

var payload = []byte("owned standalone runtime fixture")
var target = policy.Digest(payload) + ".exe"
var fixtureNow = time.Date(2026, 11, 29, 12, 0, 0, 0, time.UTC)
var fixtureHost = policy.Host{Environment: policy.Test, Profile: "standalone-dev-windows-x64", OSBuild: 22631, ABIMajor: 1, ABIMinor: 2}

type fakeVerifier struct {
	verify     func(provisioner.VerificationRequest)
	expires    time.Time
	commit     func() error
	revalidate func(time.Time) error
}

func (v fakeVerifier) Verify(_ context.Context, a provisioner.VerificationRequest) (provisioner.VerifiedTarget, error) {
	if v.verify != nil {
		v.verify(a)
	}
	expires := v.expires
	if expires.IsZero() {
		expires = fixtureNow.Add(time.Hour)
	}
	return fakeTarget{policy.TargetIdentity{Name: a.TargetName, SHA256: policy.Digest(payload), Length: int64(len(payload))}, a.Host.Channel, expires, v.commit, v.revalidate}, nil
}

type fakeTarget struct {
	id         policy.TargetIdentity
	channel    provisioner.Channel
	expires    time.Time
	commit     func() error
	revalidate func(time.Time) error
}

func (v fakeTarget) TargetIdentity() policy.TargetIdentity        { return v.id }
func (v fakeTarget) TargetChannel() provisioner.Channel           { return v.channel }
func (v fakeTarget) ExpiresAt() time.Time                         { return v.expires }
func (v fakeTarget) ApplicabilityExpiresAt() time.Time            { return v.expires }
func (v fakeTarget) ApplicabilityIdentity() policy.TargetIdentity { return v.id }
func (v fakeTarget) ApplicabilityChannel() provisioner.Channel    { return v.channel }
func (v fakeTarget) Commit(context.Context) (time.Time, error) {
	if v.commit != nil {
		return fixtureNow, v.commit()
	}
	return fixtureNow, nil
}
func (v fakeTarget) VerifyPayload(b []byte) error {
	if policy.Digest(b) != v.id.SHA256 || int64(len(b)) != v.id.Length {
		return errors.New("invalid fixture bytes")
	}
	return nil
}
func (v fakeTarget) Revalidate(_ context.Context, now time.Time) error {
	if v.revalidate != nil {
		return v.revalidate(now)
	}
	return nil
}

type fixtureService struct {
	auth      func(context.Context, provisioner.DeviceCredential) (provisioner.Session, []provisioner.Channel, error)
	authorize func() error
	download  func(context.Context, io.Writer) error
	revoke    func() error
}

func (s *fixtureService) Authenticate(ctx context.Context, creds provisioner.DeviceCredential) (provisioner.Session, []provisioner.Channel, error) {
	if s.auth != nil {
		return s.auth(ctx, creds)
	}
	return provisioner.Session("fixture-session"), []provisioner.Channel{provisioner.Stable, provisioner.Beta}, nil
}
func (s *fixtureService) AuthorizeTarget(_ context.Context, session provisioner.Session, _ provisioner.Channel, _ string) (provisioner.Authorization, error) {
	if string(session) != "fixture-session" {
		return provisioner.Authorization{}, errors.New("session mismatch")
	}
	if s.authorize != nil {
		if err := s.authorize(); err != nil {
			return provisioner.Authorization{}, err
		}
	}
	return provisioner.Authorization{TargetName: target, Bundle: provisioner.MetadataBundle{Root: []byte("service-root")}}, nil
}
func (s *fixtureService) Download(ctx context.Context, _ provisioner.Session, name string, size int64, w io.Writer) error {
	if name != target || size != int64(len(payload)) {
		return errors.New("target mismatch")
	}
	if s.download != nil {
		return s.download(ctx, w)
	}
	_, err := w.Write(payload)
	return err
}
func (s *fixtureService) Revoke(context.Context, provisioner.Session) error {
	if s.revoke != nil {
		return s.revoke()
	}
	return nil
}

func bounded(t *testing.T) context.Context {
	t.Helper()
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	t.Cleanup(cancel)
	return ctx
}
func receive[T any](t *testing.T, ctx context.Context, ch <-chan T) T {
	t.Helper()
	select {
	case v := <-ch:
		return v
	case <-ctx.Done():
		t.Fatal("fixture did not reach its synchronization point")
		var zero T
		return zero
	}
}
func must(t *testing.T, err error) {
	t.Helper()
	if err != nil {
		var f *provisioner.Failure
		if errors.As(err, &f) {
			t.Fatalf("code %d at stage %d: %v", f.Code, f.Stage, errors.Unwrap(f))
		}
		t.Fatal(err)
	}
}
func code(t *testing.T, err error, want provisioner.ErrorCode) {
	t.Helper()
	var f *provisioner.Failure
	if !errors.As(err, &f) || f.Code != want {
		if f != nil {
			t.Fatalf("got %d (cause %v), want code %d", f.Code, errors.Unwrap(f), want)
		}
		t.Fatalf("got %v, want code %d", err, want)
	}
}
func coordinator(t *testing.T, root string, svc *fixtureService, v fakeVerifier) *provisioner.Coordinator {
	t.Helper()
	c, err := provisioner.NewFixture(svc, svc, v, fixtureHost, root, func() time.Time { return fixtureNow })
	must(t, err)
	t.Cleanup(func() {
		ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
		defer cancel()
		must(t, c.Close(ctx))
	})
	return c
}
func authenticate(t *testing.T, ctx context.Context, c *provisioner.Coordinator, g uint32) {
	t.Helper()
	creds := []byte("device-fixture")
	events := provisioner.NewEvents()
	out, err := c.Authenticate(ctx, g, creds, events)
	must(t, err)
	if len(out) != 2 || receive(t, ctx, events.Receive()).Kind != provisioner.EventEntitlements {
		t.Fatal("missing entitlements")
	}
	for _, b := range creds {
		if b != 0 {
			t.Fatal("credentials survived")
		}
	}
}
func emptyStage(t *testing.T, root string) {
	t.Helper()
	entries, err := os.ReadDir(root)
	must(t, err)
	if len(entries) != 0 {
		t.Fatalf("%d staging entries survived", len(entries))
	}
}

func TestFreshTransferTrustInputsAndHandoffLease(t *testing.T) {
	ctx := bounded(t)
	root := t.TempDir()
	downloads := 0
	svc := &fixtureService{download: func(_ context.Context, w io.Writer) error { downloads++; _, err := w.Write(payload); return err }}
	v := fakeVerifier{verify: func(req provisioner.VerificationRequest) {
		want := fixtureHost
		want.Channel = provisioner.Stable
		if req.Host != want || req.Now != fixtureNow || string(req.Bundle.Root) != "service-root" {
			t.Error("trust inputs sourced from the wrong boundary")
		}
	}}
	c := coordinator(t, root, svc, v)
	other := coordinator(t, root, svc, v)
	for round := uint32(0); round < 2; round++ {
		authenticate(t, ctx, c, 2*round+1)
		events := provisioner.NewEvents()
		staged, err := c.Provision(ctx, 2*round+2, provisioner.Stable, target, events)
		must(t, err)
		if !staged.Handoff().Valid() || staged.Handoff().Digest() != policy.Digest(payload) {
			t.Fatal("invalid handoff")
		}
		for _, stage := range []provisioner.Stage{provisioner.StageVerifyMetadata, provisioner.StageDownload} {
			e := receive(t, ctx, events.Receive())
			if e.Kind != provisioner.EventState || e.Stage != stage {
				t.Fatalf("stage: %+v", e)
			}
		}
		e := receive(t, ctx, events.Receive())
		if e.Kind != provisioner.EventProgress || e.Done != uint64(len(payload)) {
			t.Fatalf("progress: %+v", e)
		}
		e = receive(t, ctx, events.Receive())
		if e.Kind != provisioner.EventState || e.Stage != provisioner.StageVerifyArtifact {
			t.Fatalf("artifact stage: %+v", e)
		}
		e = receive(t, ctx, events.Receive())
		if e.Kind != provisioner.EventReady || e.Ready == nil {
			t.Fatal("missing pathless ready")
		}
		e.Ready.SHA256 = [32]byte{}
		if !staged.Handoff().Valid() {
			t.Fatal("event aliases handoff")
		}
		_, err = other.Authenticate(ctx, 1, []byte("device"), nil)
		code(t, err, provisioner.CodeAlreadyRunning)
		must(t, staged.Close())
		emptyStage(t, root)
	}
	if downloads != 2 {
		t.Fatalf("expected fresh bytes every start, got %d", downloads)
	}
	authenticate(t, ctx, other, 1)
}
func TestFailedTransferNeverPublishesAndCleans(t *testing.T) {
	corrupt := append([]byte(nil), payload...)
	corrupt[0] ^= 1
	for _, tc := range []struct {
		name  string
		bytes []byte
		want  provisioner.ErrorCode
	}{
		{"short", payload[:len(payload)-1], provisioner.CodeSizeMismatch},
		{"oversize", append(append([]byte(nil), payload...), 0), provisioner.CodeResponseTooLarge},
		{"same-length-corruption", corrupt, provisioner.CodeDigestMismatch},
	} {
		t.Run(tc.name, func(t *testing.T) {
			ctx := bounded(t)
			root := t.TempDir()
			c := coordinator(t, root, &fixtureService{download: func(_ context.Context, w io.Writer) error { _, _ = w.Write(tc.bytes); return nil }}, fakeVerifier{})
			authenticate(t, ctx, c, 1)
			events := provisioner.NewEvents()
			artifact, err := c.Provision(ctx, 2, provisioner.Stable, target, events)
			code(t, err, tc.want)
			if artifact != nil {
				t.Fatal("failed transfer returned handoff")
			}
			for len(events.Receive()) != 0 {
				if (<-events.Receive()).Kind == provisioner.EventReady {
					t.Fatal("failed transfer published handoff")
				}
			}
			emptyStage(t, root)
		})
	}
}

func TestCancelBeforeCommitAndDuplicateGeneration(t *testing.T) {
	ctx := bounded(t)
	root := t.TempDir()
	started := make(chan struct{})
	svc := &fixtureService{download: func(ctx context.Context, w io.Writer) error {
		_, err := w.Write(payload)
		close(started)
		<-ctx.Done()
		return err
	}}
	c := coordinator(t, root, svc, fakeVerifier{})
	authenticate(t, ctx, c, 1)
	result := make(chan error, 1)
	events := provisioner.NewEvents()
	go func() { _, err := c.Provision(ctx, 2, provisioner.Stable, target, events); result <- err }()
	receive(t, ctx, started)
	_, err := c.Provision(ctx, 2, provisioner.Stable, target, nil)
	code(t, err, provisioner.CodeProtocolViolation)
	_, err = c.Authenticate(ctx, 3, []byte("device"), nil)
	code(t, err, provisioner.CodeAlreadyRunning)
	c.Cancel(2)
	code(t, receive(t, ctx, result), provisioner.CodeCancelled)
	for len(events.Receive()) != 0 {
		if (<-events.Receive()).Kind == provisioner.EventReady {
			t.Fatal("Ready raced past cancellation")
		}
	}
	emptyStage(t, root)
}

func TestLateAuthenticationIsWipedAndCloseFencesAdmission(t *testing.T) {
	ctx := bounded(t)
	started, release, revoked := make(chan struct{}), make(chan struct{}), make(chan struct{})
	token := provisioner.Session("late-token")
	svc := &fixtureService{auth: func(context.Context, provisioner.DeviceCredential) (provisioner.Session, []provisioner.Channel, error) {
		close(started)
		select {
		case <-release:
		case <-ctx.Done():
		}
		return token, []provisioner.Channel{provisioner.Stable}, nil
	}, revoke: func() error { close(revoked); return nil }}
	c := coordinator(t, t.TempDir(), svc, fakeVerifier{})
	events := provisioner.NewEvents()
	result := make(chan error, 1)
	go func() { _, err := c.Authenticate(ctx, 1, []byte("device"), events); result <- err }()
	receive(t, ctx, started)
	c.Cancel(1)
	code(t, receive(t, ctx, result), provisioner.CodeCancelled)
	_, err := c.Authenticate(ctx, 2, []byte("device"), nil)
	code(t, err, provisioner.CodeAlreadyRunning)
	cancelled, stop := context.WithCancel(ctx)
	stop()
	code(t, c.Close(cancelled), provisioner.CodeCancelled)
	_, err = c.Authenticate(ctx, 2, []byte("device"), nil)
	code(t, err, provisioner.CodeCancelled)
	close(release)
	receive(t, ctx, revoked)
	must(t, c.Close(ctx))
	if len(events.Receive()) != 0 {
		t.Fatal("late entitlements published")
	}
	for _, b := range token {
		if b != 0 {
			t.Fatal("late token retained")
		}
	}
}

func TestCleanupFailureSurvivesTransferFailureAndRetainsLease(t *testing.T) {
	ctx := bounded(t)
	root := t.TempDir()
	svc := &fixtureService{download: func(_ context.Context, w io.Writer) error {
		if err := os.WriteFile(filepath.Join(root, policy.Digest(payload), "fixture-lock"), []byte("block empty directory"), 0600); err != nil {
			t.Error(err)
		}
		return &provisioner.Failure{Code: provisioner.CodeTruncated}
	}}
	c := coordinator(t, root, svc, fakeVerifier{})
	other := coordinator(t, root, svc, fakeVerifier{})
	authenticate(t, ctx, c, 1)
	_, err := c.Provision(ctx, 2, provisioner.Stable, target, nil)
	code(t, err, provisioner.CodeTruncated)
	var cleanup *provisioner.CleanupFailure
	if !errors.As(err, &cleanup) {
		t.Fatal("cleanup failure lost")
	}
	_, err = other.Authenticate(ctx, 1, []byte("device"), nil)
	code(t, err, provisioner.CodeAlreadyRunning)
	must(t, os.Remove(filepath.Join(root, policy.Digest(payload), "fixture-lock")))
	must(t, c.Close(ctx))
	emptyStage(t, root)
	authenticate(t, ctx, other, 1)
}

func TestExpiredMetadataAndRollbackNeverPublish(t *testing.T) {
	for _, tc := range []struct {
		name string
		v    fakeVerifier
		want provisioner.ErrorCode
	}{
		{"signed-expiry", fakeVerifier{expires: fixtureNow}, provisioner.CodeMetadataExpired},
		{"rollback-commit", fakeVerifier{commit: func() error { return policy.ErrRollback }}, provisioner.CodeRollback},
	} {
		t.Run(tc.name, func(t *testing.T) {
			ctx := bounded(t)
			root := t.TempDir()
			c := coordinator(t, root, &fixtureService{}, tc.v)
			authenticate(t, ctx, c, 1)
			staged, err := c.Provision(ctx, 2, provisioner.Stable, target, nil)
			code(t, err, tc.want)
			if staged != nil {
				t.Fatal("rejected release returned handoff")
			}
			emptyStage(t, root)
		})
	}
}

func TestTrustRevalidatedAtPublicationAndClaim(t *testing.T) {
	t.Run("clock regression at publication", func(t *testing.T) {
		ctx := bounded(t)
		root := t.TempDir()
		c := coordinator(t, root, &fixtureService{}, fakeVerifier{revalidate: func(time.Time) error { return policy.ErrClock }})
		authenticate(t, ctx, c, 1)
		staged, err := c.Provision(ctx, 2, provisioner.Stable, target, nil)
		if staged != nil {
			t.Fatal("clock regression published Ready")
		}
		code(t, err, provisioner.CodeMetadataInvalid)
		emptyStage(t, root)
	})
	t.Run("root rotation at claim", func(t *testing.T) {
		ctx := bounded(t)
		root := t.TempDir()
		rotated := false
		v := fakeVerifier{revalidate: func(time.Time) error {
			if rotated {
				return policy.ErrRollback
			}
			return nil
		}}
		c := coordinator(t, root, &fixtureService{}, v)
		authenticate(t, ctx, c, 1)
		staged, err := c.Provision(ctx, 2, provisioner.Stable, target, nil)
		must(t, err)
		rotated = true
		_, err = staged.Claim(ctx)
		code(t, err, provisioner.CodeStartFailed)
		must(t, staged.Close())
		emptyStage(t, root)
	})
}
