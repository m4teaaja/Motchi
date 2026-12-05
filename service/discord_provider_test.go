package service

import (
	"context"
	"errors"
	"io"
	"net/http"
	"strings"
	"testing"
)

type providerRoundTripFunc func(*http.Request) (*http.Response, error)

func (f providerRoundTripFunc) RoundTrip(r *http.Request) (*http.Response, error) { return f(r) }

func TestDiscordProviderClientClassifiesEveryOperation(t *testing.T) {
	for _, operation := range []string{"redemption", "identity", "membership"} {
		for _, tc := range []struct {
			name   string
			status int
			body   string
			err    error
			outage bool
		}{
			{name: "timeout", err: context.DeadlineExceeded, outage: true},
			{name: "transport", err: io.ErrUnexpectedEOF, outage: true},
			{name: "429", status: http.StatusTooManyRequests, body: "ignored", outage: true},
			{name: "5xx", status: http.StatusBadGateway, body: "ignored", outage: true},
			{name: "refused 3xx", status: http.StatusFound, outage: false},
			{name: "malformed 200", status: http.StatusOK, body: `{"duplicate":1,"duplicate":2}`, outage: false},
		} {
			t.Run(operation+"/"+tc.name, func(t *testing.T) {
				p := discordProvider{config: validFlowConfig(), http: &http.Client{Transport: providerRoundTripFunc(func(r *http.Request) (*http.Response, error) {
					if tc.err != nil {
						return nil, tc.err
					}
					return &http.Response{StatusCode: tc.status, Header: make(http.Header), Body: io.NopCloser(strings.NewReader(tc.body)), Request: r}, nil
				})}}
				var err error
				switch operation {
				case "redemption":
					_, err = p.redeem(context.Background(), "code", strings.Repeat("a", 43))
				case "identity":
					_, err = p.Identity(context.Background(), "opaque-token")
				case "membership":
					_, err = p.Membership(context.Background(), "123456789012345678")
				}
				if got := providerOutage(err); got != tc.outage {
					t.Fatalf("providerOutage(%v) = %t, want %t", err, got, tc.outage)
				}
				if tc.outage && !errors.Is(err, ErrUnavailable) {
					t.Fatalf("outage classified as %v, want ErrUnavailable", err)
				}
			})
		}
	}
}

func TestDiscordProviderClientKeepsWrappedDenialsAndCancellation(t *testing.T) {
	for name, cause := range map[string]error{"denial": ErrUnauth, "forbidden": ErrForbidden, "canceled": context.Canceled, "not found": ErrNotFound} {
		p := discordProvider{config: validFlowConfig(), http: &http.Client{Transport: providerRoundTripFunc(func(*http.Request) (*http.Response, error) {
			return nil, cause
		})}}
		_, redeemErr := p.redeem(context.Background(), "code", strings.Repeat("a", 43))
		_, identityErr := p.Identity(context.Background(), "opaque-token")
		_, membershipErr := p.Membership(context.Background(), "123456789012345678")
		for operation, err := range map[string]error{"redemption": redeemErr, "identity": identityErr, "membership": membershipErr} {
			if providerOutage(err) || !errors.Is(err, cause) {
				t.Errorf("%s/%s = %v, outage %t; want the original category and no outage", name, operation, err, providerOutage(err))
			}
		}
	}
}

type canceledBody struct{}

func (canceledBody) Read([]byte) (int, error) { return 0, context.Canceled }
func (canceledBody) Close() error             { return nil }

func TestDiscordProviderClientKeepsCancellationDuringBodyRead(t *testing.T) {
	p := discordProvider{config: validFlowConfig(), http: &http.Client{Transport: providerRoundTripFunc(func(r *http.Request) (*http.Response, error) {
		return &http.Response{StatusCode: http.StatusOK, Header: make(http.Header), Body: canceledBody{}, Request: r}, nil
	})}}
	_, redeemErr := p.redeem(context.Background(), "code", strings.Repeat("a", 43))
	_, identityErr := p.Identity(context.Background(), "opaque-token")
	_, membershipErr := p.Membership(context.Background(), "123456789012345678")
	for operation, err := range map[string]error{"redemption": redeemErr, "identity": identityErr, "membership": membershipErr} {
		if providerOutage(err) || !errors.Is(err, context.Canceled) {
			t.Errorf("%s = %v, outage %t; want cancellation and no outage", operation, err, providerOutage(err))
		}
	}
}
