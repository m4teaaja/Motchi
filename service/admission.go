package service

import (
	"sync"
	"time"
)

type Clock interface{ Now() time.Time }
type wallClock struct{}

func (wallClock) Now() time.Time { return time.Now() }

type AdmissionConfig struct {
	Window                                              time.Duration
	PerAlias, PerAccount, PerSource, Shared, MaxBuckets int
}
type bucket struct {
	start      time.Time
	count      int
	generation uint64
}
type Admission struct {
	mu                         sync.Mutex
	cfg                        AdmissionConfig
	clock                      Clock
	epoch                      time.Time
	aliases, accounts, sources map[string]bucket
	shared                     bucket
	generation                 uint64
}

func NewAdmission(cfg AdmissionConfig, clock Clock) *Admission {
	if cfg.Window <= 0 {
		cfg.Window = time.Minute
	}
	if cfg.PerAlias <= 0 {
		cfg.PerAlias = 5
	}
	if cfg.PerAccount <= 0 {
		cfg.PerAccount = 8
	}
	if cfg.PerSource <= 0 {
		cfg.PerSource = 20
	}
	if cfg.Shared <= 0 {
		cfg.Shared = 100
	}
	if cfg.MaxBuckets <= 0 {
		cfg.MaxBuckets = 4096
	}
	if clock == nil {
		clock = wallClock{}
	}
	return &Admission{cfg: cfg, clock: clock, epoch: clock.Now(), aliases: map[string]bucket{}, accounts: map[string]bucket{}, sources: map[string]bucket{}}
}

type reservationState uint8

const (
	reserved reservationState = iota
	started
	refunded
)

type Reservation struct {
	a                                          *Admission
	alias, account, source                     string
	aliasGen, accountGen, sourceGen, sharedGen uint64
	state                                      reservationState
}

func (a *Admission) Reserve(alias, account, source string) (*Reservation, bool) {
	if alias == "" || account == "" || source == "" {
		return nil, false
	}
	return a.reserve(alias, account, source, true)
}

func (a *Admission) reserve(alias, account, source string, shared bool) (*Reservation, bool) {
	a.mu.Lock()
	defer a.mu.Unlock()
	now := a.clock.Now()
	type dimension struct {
		buckets    map[string]bucket
		key        string
		limit      int
		generation *uint64
	}
	r := &Reservation{a: a, alias: alias, account: account, source: source}
	dimensions := [...]dimension{
		{a.aliases, alias, a.cfg.PerAlias, &r.aliasGen},
		{a.accounts, account, a.cfg.PerAccount, &r.accountGen},
		{a.sources, source, a.cfg.PerSource, &r.sourceGen},
	}
	sh := a.current(a.shared, now)
	// Validate every dimension before changing any counter: rejected traffic cannot
	// consume shared credits (F-01) or another identity's capacity.
	if shared && sh.count >= a.cfg.Shared {
		return nil, false
	}
	for _, d := range dimensions {
		if d.key != "" && a.current(d.buckets[d.key], now).count >= d.limit {
			return nil, false
		}
	}
	if a.bucketsFull(alias, account, source) {
		for _, buckets := range []map[string]bucket{a.aliases, a.accounts, a.sources} {
			for key, b := range buckets {
				if a.expired(b, now) {
					delete(buckets, key)
				}
			}
		}
		if a.bucketsFull(alias, account, source) {
			return nil, false
		}
	}
	for _, d := range dimensions {
		if d.key != "" {
			b := a.charge(a.current(d.buckets[d.key], now))
			d.buckets[d.key] = b
			*d.generation = b.generation
		}
	}
	if shared {
		a.shared = a.charge(sh)
		r.sharedGen = a.shared.generation
	}
	return r, true
}
func (a *Admission) charge(b bucket) bucket {
	if b.generation == 0 {
		a.generation++
		b.generation = a.generation
	}
	b.count++
	return b
}
func (a *Admission) bucketsFull(alias, account, source string) bool {
	newKeys := 0
	if _, ok := a.aliases[alias]; !ok && alias != "" {
		newKeys++
	}
	if _, ok := a.accounts[account]; !ok && account != "" {
		newKeys++
	}
	if _, ok := a.sources[source]; !ok && source != "" {
		newKeys++
	}
	return len(a.aliases)+len(a.accounts)+len(a.sources)+newKeys > a.cfg.MaxBuckets
}
func (a *Admission) current(b bucket, now time.Time) bucket {
	start := a.windowStart(now)
	if b.generation == 0 || !b.start.Equal(start) {
		return bucket{start: start}
	}
	return b
}
func (a *Admission) windowStart(now time.Time) time.Time {
	elapsed := now.Sub(a.epoch)
	if elapsed < 0 {
		return a.epoch
	}
	return a.epoch.Add(elapsed / a.cfg.Window * a.cfg.Window)
}
func (a *Admission) expired(b bucket, now time.Time) bool {
	return b.generation == 0 || !b.start.Equal(a.windowStart(now))
}
func (r *Reservation) Start() bool {
	if r == nil {
		return false
	}
	r.a.mu.Lock()
	defer r.a.mu.Unlock()
	if r.state != reserved {
		return false
	}
	a := r.a
	now := a.clock.Now()
	stale := r.alias != "" && a.expired(a.aliases[r.alias], now) ||
		r.account != "" && a.expired(a.accounts[r.account], now) ||
		r.source != "" && a.expired(a.sources[r.source], now) ||
		r.sharedGen != 0 && a.expired(a.shared, now)
	if stale {
		r.state = refunded
		refund(a.aliases, r.alias, r.aliasGen)
		refund(a.accounts, r.account, r.accountGen)
		refund(a.sources, r.source, r.sourceGen)
		if r.sharedGen != 0 && a.shared.generation == r.sharedGen && a.shared.start.Equal(a.windowStart(now)) {
			a.shared.count--
		}
		return false
	}
	r.state = started
	return true
}
func (r *Reservation) RefundUnstarted() bool {
	if r == nil {
		return false
	}
	a := r.a
	a.mu.Lock()
	defer a.mu.Unlock()
	if r.state != reserved {
		return false
	}
	r.state = refunded
	refund(a.aliases, r.alias, r.aliasGen)
	refund(a.accounts, r.account, r.accountGen)
	refund(a.sources, r.source, r.sourceGen)
	if r.sharedGen != 0 && a.shared.generation == r.sharedGen {
		a.shared.count--
	}
	return true
}

func refund(buckets map[string]bucket, key string, generation uint64) {
	b := buckets[key]
	if generation == 0 || b.generation != generation {
		return
	}
	b.count--
	if b.count == 0 {
		delete(buckets, key)
	} else {
		buckets[key] = b
	}
}
