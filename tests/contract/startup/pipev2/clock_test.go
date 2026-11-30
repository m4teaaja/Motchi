package pipev2

import (
	"math"
	"slices"
	"testing"
)

func signedDeadline(utc, subUS, mono uint64, signed []uint64, trusted bool) (uint64, bool) {
	if !trusted || len(signed) == 0 || subUS >= 1000 {
		return 0, false
	}
	earliest := slices.Min(signed)
	if earliest <= utc {
		return 0, false
	}
	remaining := earliest - utc
	if subUS != 0 {
		remaining--
	}
	if math.MaxUint64-mono < remaining {
		return 0, false
	}
	return mono + remaining, true
}

func TestV2ExpiryConversionGoldens(t *testing.T) {
	var cases []struct {
		Name                                                                string
		UTC, SubUS, Mono, Published, TTL, Host, Deadline, Arrival, LaterUTC uint64
		Signed                                                              []uint64
		Untrusted, Overflow, Invalid                                        bool
	}
	load(t, "fixtures/pipe-v2/clock.json", &cases)
	for _, tc := range cases {
		t.Run(tc.Name, func(t *testing.T) {
			mono := tc.Mono
			if tc.Overflow {
				mono = math.MaxUint64 - 3
			}
			signed, ok := signedDeadline(tc.UTC, tc.SubUS, mono, tc.Signed, !tc.Untrusted)
			ok = ok && signed > tc.Published && tc.Host > tc.Published && math.MaxUint64-tc.Published >= tc.TTL
			if ok == tc.Invalid {
				t.Fatalf("validity %v, want %v", ok, !tc.Invalid)
			}
			if !ok {
				return
			}
			// Publication and any later UTC changes cannot restart the signed or TTL clocks.
			expiry := min(signed, tc.Published+tc.TTL, tc.Host)
			if expiry != tc.Deadline {
				t.Fatalf("expiry %d, want %d", expiry, tc.Deadline)
			}
			if tc.Arrival != 0 && tc.Arrival < expiry {
				t.Fatal("late offer must be expired")
			}
			if tc.LaterUTC != 0 {
				moved, _ := signedDeadline(tc.LaterUTC, tc.SubUS, expiry, tc.Signed, true)
				if moved <= expiry {
					t.Fatal("rollback fixture does not expose an improper recomputation")
				}
			}
		})
	}
}
