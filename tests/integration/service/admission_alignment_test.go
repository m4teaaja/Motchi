package service_test

import (
	"encoding/json"
	"fmt"
	"os"
	"regexp"
	"testing"
	"time"

	svc "github.com/m4teaaja/Motchi/service"
)

type alignmentClock struct{ now time.Time }

func (c *alignmentClock) Now() time.Time { return c.now }

type quotaVector struct {
	Name  string `json:"name"`
	Steps []struct {
		Action, Want, Route, ID, Account, Device, Source string
		Now, Repeat                                      int
		Unique, UniqueSource                             bool
	} `json:"steps"`
}
type laneVector struct {
	Name, Lane string
	Steps      []struct{ Action, ID, Source, Account, Want string }
}
type alignmentPolicy struct {
	Quota     []quotaVector `json:"quota"`
	Admission []laneVector  `json:"admission"`
}

func loadAlignmentPolicy(t *testing.T) alignmentPolicy {
	t.Helper()
	raw, err := os.ReadFile("../../../contracts/http/fixtures/v2/policy.json")
	if err != nil {
		t.Fatal(err)
	}
	var p alignmentPolicy
	if err := json.Unmarshal(raw, &p); err != nil {
		t.Fatal(err)
	}
	return p
}

var alignedReleaseRoute = regexp.MustCompile(`^/v1/releases/(metadata/(timestamp\.json|[1-9][0-9]{0,9}\.(root|snapshot|targets|stable|beta|dev)\.json)|targets/[0-9a-f]{64}\.[a-z0-9][a-z0-9.-]{0,95})$`)

func alignmentMetered(route string) bool {
	return route == "/v2/me" || alignedReleaseRoute.MatchString(route)
}

func TestProviderQuotaReplayMatchesHTTPV2Goldens(t *testing.T) {
	clock := &alignmentClock{now: time.Unix(0, 0)}
	for _, vector := range loadAlignmentPolicy(t).Quota {
		t.Run(vector.Name, func(t *testing.T) {
			clock.now = time.Unix(0, 0)
			a := svc.NewAdmission(svc.AdmissionConfig{Window: time.Minute, PerAccount: 32, PerDevice: 32, PerSource: 96, Shared: 512, MaxBuckets: 8192}, clock)
			reservations := map[string]*svc.Reservation{}
			states := map[string]string{}
			for index, step := range vector.Steps {
				clock.now = time.UnixMilli(int64(step.Now))
				account, device, source := step.Account, step.Device, step.Source
				if account == "" {
					account = "a1"
				}
				if device == "" {
					device = "d1"
				}
				if source == "" {
					source = "s1"
				}
				if step.Unique {
					account, device = fmt.Sprintf("a-%d", index), fmt.Sprintf("d-%d", index)
				}
				if step.UniqueSource {
					source = fmt.Sprintf("s-%d", index)
				}
				id := step.ID
				if id == "" {
					id = fmt.Sprintf("auto-%d", index)
				}
				got := "unknown"
				switch step.Action {
				case "reserve":
					if step.Route != "" && !alignmentMetered(step.Route) {
						got = "404"
						break
					}
					n := step.Repeat
					if n < 1 {
						n = 1
					}
					for repeat := 0; repeat < n; repeat++ {
						currentAccount, currentDevice, currentSource := account, device, source
						if step.Unique {
							currentAccount, currentDevice = fmt.Sprintf("a-%d", index*n+repeat), fmt.Sprintf("d-%d", index*n+repeat)
						}
						if step.UniqueSource {
							currentSource = fmt.Sprintf("s-%d", index*n+repeat)
						}
						reservation, ok := a.ReserveDelivery(currentAccount, currentDevice, currentSource)
						if !ok {
							got = "429"
							break
						}
						if step.ID == "" {
							if reservation.Start() {
								got = "started"
							} else {
								got = "503"
							}
						} else {
							reservations[id], states[id], got = reservation, "reserved", "reserved"
						}
						if got != step.Want {
							break
						}
					}
				case "start", "refund":
					reservation := reservations[id]
					if reservation == nil || states[id] != "reserved" {
						got = "ignored"
						break
					}
					if step.Action == "start" {
						if reservation.Start() {
							states[id], got = "started", "started"
						} else {
							states[id], got = "expired", "503"
						}
					} else if reservation.RefundUnstarted() {
						states[id], got = "refunded", "refunded"
					} else {
						states[id], got = "expired", "expired"
					}
				case "counts":
					counts := a.DeliveryCounts(account, device, source)
					got = fmt.Sprintf("%d/%d/%d/%d", counts[0], counts[1], counts[2], counts[3])
				}
				if got != step.Want {
					t.Fatalf("step %d %s: got %q, want %q", index+1, step.Action, got, step.Want)
				}
			}
		})
	}
}

func TestProviderConcurrencyReplayMatchesHTTPV2Goldens(t *testing.T) {
	p := loadAlignmentPolicy(t)
	var openapi struct {
		Limits struct {
			Concurrency map[string]struct {
				Shared  int `json:"shared"`
				Source  int `json:"trusted_source"`
				Account int `json:"account"`
			} `json:"concurrency"`
			StartupRootAttempts int `json:"startup_root_attempts"`
		} `json:"x-motchi-limits"`
	}
	raw, err := os.ReadFile("../../../contracts/http/openapi-v2.json")
	if err != nil {
		t.Fatal(err)
	}
	if err = json.Unmarshal(raw, &openapi); err != nil {
		t.Fatal(err)
	}
	if openapi.Limits.StartupRootAttempts != 26 {
		t.Fatalf("root budget %d, want 26", openapi.Limits.StartupRootAttempts)
	}
	for _, vector := range p.Admission {
		t.Run(vector.Name, func(t *testing.T) {
			caps, ok := openapi.Limits.Concurrency[vector.Lane]
			if !ok {
				t.Fatalf("missing %s lane caps", vector.Lane)
			}
			lane := svc.NewConcurrencyLane(svc.LaneCaps{Shared: caps.Shared, Source: caps.Source, Account: caps.Account})
			for index, step := range vector.Steps {
				got := "unknown"
				switch step.Action {
				case "queue":
					got = lane.Enqueue(svc.LaneRequest{ID: step.ID, Source: step.Source, Account: step.Account})
				case "dispatch":
					got = lane.Dispatch()
				case "release":
					if lane.Release(step.ID) == "released" {
						got = "released"
					} else {
						got = "blocked"
					}
				}
				if got != step.Want {
					t.Fatalf("step %d %s: got %q, want %q", index+1, step.Action, got, step.Want)
				}
			}
		})
	}
}
