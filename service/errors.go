package service

import "errors"

var (
	ErrNotFound    = errors.New("not found")
	ErrUnavailable = errors.New("unavailable")
	ErrConflict    = errors.New("conflict")
	ErrUnauth      = errors.New("unauthenticated")
	ErrForbidden   = errors.New("forbidden")
	ErrInvalid     = errors.New("invalid request")
	ErrCapacity    = errors.New("capacity exhausted")
)

type APIError struct {
	Status     int
	Code       string
	RetryAfter int
}

func (e *APIError) Error() string { return e.Code }
