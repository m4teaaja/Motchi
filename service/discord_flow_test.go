package service

import (
	"errors"
	"testing"
)

type durableFlowStore struct{ V2Repository }

func (durableFlowStore) durableV2Marker() {}

func TestNewDiscordV2RequiresQualifiedClock(t *testing.T) {
	_, err := NewDiscordV2(Config{}, durableFlowStore{}, nil, nil, nil)
	if !errors.Is(err, ErrInvalid) {
		t.Fatalf("constructor accepted missing qualified clock: %v", err)
	}
}
