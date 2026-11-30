package handoff_test

import (
	"context"
	"errors"
	"io"
	"testing"
	"time"

	"github.com/m4teaaja/Motchi/client/provisioner"
	policy "github.com/m4teaaja/Motchi/release/policy"
)

var bytes = []byte("signed-fixture-bytes")

type verifier struct{ expires time.Time }
type verified struct {
	id      policy.TargetIdentity
	ch      provisioner.Channel
	expires time.Time
}

func (v verifier) Verify(_ context.Context, a provisioner.VerificationRequest) (provisioner.VerifiedTarget, error) {
	return verified{policy.TargetIdentity{Name: a.TargetName, SHA256: policy.Digest(bytes), Length: int64(len(bytes))}, a.Host.Channel, v.expires}, nil
}
func (v verified) TargetIdentity() policy.TargetIdentity { return v.id }
func (v verified) TargetChannel() provisioner.Channel    { return v.ch }
func (v verified) VerifyPayload(got []byte) error {
	if policy.Digest(got) != v.id.SHA256 || int64(len(got)) != v.id.Length {
		return errors.New("digest mismatch")
	}
	return nil
}

type service struct{ name string }

func (s service) Authenticate(context.Context, provisioner.DeviceCredential) (provisioner.Session, []provisioner.Channel, error) {
	return provisioner.Session("opaque"), []provisioner.Channel{provisioner.Stable}, nil
}
func (s service) AuthorizeTarget(_ context.Context, _ provisioner.Session, ch provisioner.Channel, name string) (provisioner.Authorization, error) {
	return provisioner.Authorization{TargetName: name}, nil
}
func (service) Download(_ context.Context, _ provisioner.Session, _ string, _ int64, w io.Writer) error {
	_, err := w.Write(bytes)
	return err
}
func (service) Revoke(context.Context, provisioner.Session) error { return nil }

func (v verified) ExpiresAt() time.Time                      { return v.expires }
func (v verified) ApplicabilityExpiresAt() time.Time         { return v.expires }
func (v verified) Commit(context.Context) (time.Time, error) { return time.Time{}, nil }

func TestHandoffIsSingleUseAcrossCopiesAndExpiresAtSignedBoundary(t *testing.T) {
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	now := time.Date(2026, 11, 29, 12, 0, 0, 0, time.UTC)
	expires := now.Add(1250 * time.Millisecond)
	name := policy.Digest(bytes) + ".exe"
	svc := service{name}
	c, err := provisioner.NewFixture(svc, svc, verifier{expires}, policy.Host{}, t.TempDir(), func() time.Time { return now })
	if err != nil {
		t.Fatal(err)
	}
	defer func() {
		if err := c.Close(ctx); err != nil {
			t.Error(err)
		}
	}()
	provision := func(g uint32) *provisioner.StagedArtifact {
		t.Helper()
		if _, err := c.Authenticate(ctx, g, []byte("device"), nil); err != nil {
			t.Fatal(err)
		}
		artifact, err := c.Provision(ctx, g+1, provisioner.Stable, name, nil)
		if err != nil {
			t.Fatal(err)
		}
		return artifact
	}
	a := provision(1)
	if a.Handoff().ValidFor != 1250*time.Millisecond {
		t.Fatalf("validity=%s", a.Handoff().ValidFor)
	}
	copy := *a
	if _, err := a.Claim(ctx); err != nil {
		t.Fatal(err)
	}
	for _, other := range []*provisioner.StagedArtifact{a, &copy, {}, nil} {
		if _, err := other.Claim(ctx); err == nil {
			t.Fatal("replayed or forged handoff accepted")
		}
	}
	if err := a.Close(); err != nil {
		t.Fatal(err)
	}
	a = provision(3)
	now = expires
	if _, err := a.Claim(ctx); err == nil {
		t.Fatal("handoff survived earliest signed expiry")
	}
	if err := a.Close(); err != nil {
		t.Fatal(err)
	}
}
