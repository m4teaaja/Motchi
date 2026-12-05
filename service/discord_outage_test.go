package service

import (
	"context"
	"errors"
	"io"
	"net/url"
	"syscall"
	"testing"
)

func TestProviderOutageClassification(t *testing.T) {
	for _, err := range []error{ErrUnavailable, io.ErrUnexpectedEOF, context.DeadlineExceeded, syscall.ECONNRESET} {
		if !providerOutage(err) {
			t.Errorf("%v must be an outage", err)
		}
	}
	for _, err := range []error{nil, ErrUnauth, ErrForbidden, ErrNotFound, context.Canceled, io.ErrClosedPipe, errors.New("local processing failure"),
		&url.Error{Op: "Get", URL: "https://provider.test", Err: ErrUnauth}, &url.Error{Op: "Get", URL: "https://provider.test", Err: context.Canceled}} {
		if providerOutage(err) {
			t.Errorf("%v must not be an outage", err)
		}
	}
}
