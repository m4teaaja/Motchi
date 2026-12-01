package service

import (
	"context"
	"slices"
	"sync"
	"time"
)

type Clock interface{ Now() time.Time }
type wallClock struct{}

func (wallClock) Now() time.Time { return time.Now() }

type AdmissionConfig struct {
	Window                                                         time.Duration
	PerAlias, PerAccount, PerDevice, PerSource, Shared, MaxBuckets int
}
type bucket struct {
	start      time.Time
	count      int
	generation uint64
}
type Admission struct {
	mu                                  sync.Mutex
	cfg                                 AdmissionConfig
	clock                               Clock
	epoch                               time.Time
	aliases, accounts, devices, sources map[string]bucket
	shared                              bucket
	generation                          uint64
}

// DeliveryCounts reports the live V2 quota tuple in account/device/source/shared order.
func (a *Admission) DeliveryCounts(account, device, source string) [4]int {
	a.mu.Lock()
	defer a.mu.Unlock()
	now := a.clock.Now()
	return [4]int{a.current(a.accounts[account], now).count, a.current(a.devices[device], now).count,
		a.current(a.sources[source], now).count, a.current(a.shared, now).count}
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
	if cfg.PerDevice <= 0 {
		cfg.PerDevice = cfg.PerAccount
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
	return &Admission{cfg: cfg, clock: clock, epoch: clock.Now(), aliases: map[string]bucket{}, accounts: map[string]bucket{}, devices: map[string]bucket{}, sources: map[string]bucket{}}
}

type reservationState uint8

const (
	reserved reservationState = iota
	started
	refunded
	expired
)

type Reservation struct {
	a                                                     *Admission
	alias, account, device, source                        string
	aliasGen, accountGen, deviceGen, sourceGen, sharedGen uint64
	state                                                 reservationState
}

func (a *Admission) Reserve(alias, account, source string) (*Reservation, bool) {
	if alias == "" || account == "" || source == "" {
		return nil, false
	}
	return a.reserve(alias, account, source, true)
}

// ReserveDelivery atomically charges the HTTP V2 account, device, trusted-source
// and shared delivery buckets. Rejection changes no bucket.
func (a *Admission) ReserveDelivery(account, device, source string) (*Reservation, bool) {
	if account == "" || device == "" || source == "" {
		return nil, false
	}
	r, err := a.reserveDelivery(account, device, source)
	return r, err == nil
}

func (a *Admission) reserveDelivery(account, device, source string) (*Reservation, error) {
	a.mu.Lock()
	defer a.mu.Unlock()
	now := a.clock.Now()
	retry := func() error {
		remaining := a.windowStart(now).Add(a.cfg.Window).Sub(now)
		return &APIError{Status: 429, Code: "rate_limited", RetryAfter: min(3600, max(1, int((remaining+time.Second-1)/time.Second)))}
	}
	type dimension struct {
		buckets    map[string]bucket
		key        string
		limit      int
		generation *uint64
	}
	r := &Reservation{a: a, account: account, device: device, source: source}
	dimensions := [...]dimension{
		{a.accounts, account, a.cfg.PerAccount, &r.accountGen},
		{a.devices, device, a.cfg.PerDevice, &r.deviceGen},
		{a.sources, source, a.cfg.PerSource, &r.sourceGen},
	}
	shared := a.current(a.shared, now)
	if shared.count >= a.cfg.Shared {
		return nil, retry()
	}
	for _, d := range dimensions {
		if a.current(d.buckets[d.key], now).count >= d.limit {
			return nil, retry()
		}
	}
	newKeys := 0
	for _, d := range dimensions {
		if _, ok := d.buckets[d.key]; !ok {
			newKeys++
		}
	}
	if len(a.accounts)+len(a.devices)+len(a.sources)+newKeys > a.cfg.MaxBuckets {
		for _, buckets := range []map[string]bucket{a.accounts, a.devices, a.sources} {
			for key, b := range buckets {
				if a.expired(b, now) {
					delete(buckets, key)
				}
			}
		}
		newKeys = 0
		for _, d := range dimensions {
			if _, ok := d.buckets[d.key]; !ok {
				newKeys++
			}
		}
		if len(a.accounts)+len(a.devices)+len(a.sources)+newKeys > a.cfg.MaxBuckets {
			return nil, ErrUnavailable
		}
	}
	for _, d := range dimensions {
		b := a.charge(a.current(d.buckets[d.key], now))
		d.buckets[d.key] = b
		*d.generation = b.generation
	}
	a.shared = a.charge(shared)
	r.sharedGen = a.shared.generation
	return r, nil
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

func (a *Admission) admitIngress(source string) error {
	r, ok := a.reserve("", "", source, true)
	if ok {
		if r.Start() {
			return nil
		}
		return ErrUnavailable
	}
	a.mu.Lock()
	defer a.mu.Unlock()
	now := a.clock.Now()
	if a.current(a.shared, now).count >= a.cfg.Shared || a.current(a.sources[source], now).count >= a.cfg.PerSource {
		remaining := a.windowStart(now).Add(a.cfg.Window).Sub(now)
		return &APIError{Status: 429, Code: "rate_limited", RetryAfter: min(3600, max(1, int((remaining+time.Second-1)/time.Second)))}
	}
	return ErrUnavailable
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
	stale := r.alias != "" && (a.expired(a.aliases[r.alias], now) || a.aliases[r.alias].generation != r.aliasGen) ||
		r.account != "" && (a.expired(a.accounts[r.account], now) || a.accounts[r.account].generation != r.accountGen) ||
		r.device != "" && (a.expired(a.devices[r.device], now) || a.devices[r.device].generation != r.deviceGen) ||
		r.source != "" && (a.expired(a.sources[r.source], now) || a.sources[r.source].generation != r.sourceGen) ||
		r.sharedGen != 0 && (a.expired(a.shared, now) || a.shared.generation != r.sharedGen)
	if stale {
		r.state = expired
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
	now := a.clock.Now()
	stale := r.alias != "" && (a.expired(a.aliases[r.alias], now) || a.aliases[r.alias].generation != r.aliasGen) ||
		r.account != "" && (a.expired(a.accounts[r.account], now) || a.accounts[r.account].generation != r.accountGen) ||
		r.device != "" && (a.expired(a.devices[r.device], now) || a.devices[r.device].generation != r.deviceGen) ||
		r.source != "" && (a.expired(a.sources[r.source], now) || a.sources[r.source].generation != r.sourceGen) ||
		r.sharedGen != 0 && (a.expired(a.shared, now) || a.shared.generation != r.sharedGen)
	if stale {
		r.state = expired
		return false
	}
	r.state = refunded
	refund(a.aliases, r.alias, r.aliasGen)
	refund(a.accounts, r.account, r.accountGen)
	refund(a.devices, r.device, r.deviceGen)
	refund(a.sources, r.source, r.sourceGen)
	if r.sharedGen != 0 && a.shared.generation == r.sharedGen && a.shared.start.Equal(a.windowStart(a.clock.Now())) {
		a.shared.count--
	}
	return true
}

// LaneCaps and LaneRequest describe the bounded HTTP V2 fair concurrency queue.
type LaneCaps struct{ Shared, Source, Account int }
type LaneRequest struct{ ID, Source, Account string }
type ConcurrencyLane struct {
	mu             sync.Mutex
	caps           LaneCaps
	active, queued []LaneRequest
	waiters        map[string]chan struct{}
	sourceRing     []string
	lastServed     string
	lastAccount    map[string]accountHistory
	accountFIFO    []string
}

type accountHistory struct {
	account string
	expires time.Time
}

func NewConcurrencyLane(caps LaneCaps) *ConcurrencyLane {
	return &ConcurrencyLane{caps: caps, waiters: map[string]chan struct{}{}, lastAccount: map[string]accountHistory{}}
}

// Enqueue applies the contract's bounded per-source/account queue rules.
func (l *ConcurrencyLane) Enqueue(r LaneRequest) string {
	l.mu.Lock()
	defer l.mu.Unlock()
	return l.enqueue(r)
}
func (l *ConcurrencyLane) enqueue(r LaneRequest) string {
	l.expireHistory(time.Now())
	if r.ID == "" || r.Source == "" || len(l.queued) >= l.caps.Shared {
		return "503"
	}
	for _, x := range append(append([]LaneRequest{}, l.active...), l.queued...) {
		if x.ID == r.ID {
			return "503"
		}
	}
	onSource := 0
	for _, q := range l.queued {
		if q.Account == r.Account && (r.Account != "" || q.Source == r.Source) {
			return "503"
		}
		if q.Source == r.Source {
			onSource++
		}
	}
	if onSource >= 2 {
		return "503"
	}
	if onSource == 0 {
		tail := len(l.sourceRing)
		if tail > 0 && l.sourceRing[tail-1] == l.lastServed {
			tail--
		}
		l.sourceRing = slices.Insert(l.sourceRing, tail, r.Source)
	}
	l.queued = append(l.queued, r)
	return "queued"
}

// Dispatch grants one eligible request while applying source fairness before
// account preference. Repeated calls fill available shared permits.
func (l *ConcurrencyLane) Dispatch() string {
	l.mu.Lock()
	defer l.mu.Unlock()
	return l.dispatch()
}
func (l *ConcurrencyLane) dispatch() string {
	if len(l.active) == l.caps.Shared {
		return "blocked"
	}
	for cursor, source := range l.sourceRing {
		best := -1
		for n, candidate := range l.queued {
			if candidate.Source != source || !l.eligible(candidate) {
				continue
			}
			if best < 0 {
				best = n
				if candidate.Account == "" || candidate.Account != l.lastAccount[source].account {
					break
				}
				continue
			}
			if candidate.Account != "" && candidate.Account != l.lastAccount[source].account {
				best = n
				break
			}
		}
		if best < 0 {
			continue
		}
		r := l.queued[best]
		l.queued = slices.Delete(l.queued, best, best+1)
		l.active = append(l.active, r)
		if r.Account != "" {
			l.rememberAccount(source, r.Account, time.Now())
		}
		l.lastServed = source
		l.sourceRing = slices.Concat(l.sourceRing[cursor+1:], l.sourceRing[:cursor])
		if slices.ContainsFunc(l.queued, func(q LaneRequest) bool { return q.Source == source }) {
			l.sourceRing = append(l.sourceRing, source)
		}
		if ready := l.waiters[r.ID]; ready != nil {
			close(ready)
			delete(l.waiters, r.ID)
		}
		return r.ID
	}
	return "blocked"
}

func (l *ConcurrencyLane) rememberAccount(source, account string, now time.Time) {
	if _, exists := l.lastAccount[source]; !exists {
		l.accountFIFO = append(l.accountFIFO, source)
	}
	l.lastAccount[source] = accountHistory{account: account, expires: now.Add(time.Minute)}
	limit := l.caps.Shared
	if limit < 1 {
		limit = 1
	}
	for len(l.accountFIFO) > limit {
		oldest := l.accountFIFO[0]
		l.accountFIFO = l.accountFIFO[1:]
		delete(l.lastAccount, oldest)
	}
}

func (l *ConcurrencyLane) expireHistory(now time.Time) {
	for source, history := range l.lastAccount {
		if !now.Before(history.expires) {
			delete(l.lastAccount, source)
			for n, value := range l.accountFIFO {
				if value == source {
					l.accountFIFO = slices.Delete(l.accountFIFO, n, n+1)
					break
				}
			}
		}
	}
}
func (l *ConcurrencyLane) eligible(r LaneRequest) bool {
	source, account := 0, 0
	for _, a := range l.active {
		if a.Source == r.Source {
			source++
		}
		if a.Account == r.Account && r.Account != "" {
			account++
		}
	}
	return source < l.caps.Source && (r.Account == "" || l.caps.Account == 0 || account < l.caps.Account)
}

// Release retires a permit. Dispatch is explicit for replayable policy tests.
func (l *ConcurrencyLane) Release(id string) string {
	l.mu.Lock()
	defer l.mu.Unlock()
	for n, a := range l.active {
		if a.ID == id {
			l.active = slices.Delete(l.active, n, n+1)
			return "released"
		}
	}
	return "unknown"
}

// ReleaseAndDispatch retires an HTTP permit and wakes the next eligible waiter.
func (l *ConcurrencyLane) ReleaseAndDispatch(id string) string {
	l.mu.Lock()
	defer l.mu.Unlock()
	for n, a := range l.active {
		if a.ID == id {
			l.active = slices.Delete(l.active, n, n+1)
			l.dispatch()
			return "released"
		}
	}
	return "unknown"
}

// Acquire waits within the caller's request deadline and returns a permit that
// must be released once. The queue itself never exceeds the lane's shared cap.
func (l *ConcurrencyLane) Acquire(ctx context.Context, r LaneRequest) bool {
	if ctx.Err() != nil {
		return false
	}
	l.mu.Lock()
	ready := make(chan struct{})
	if l.enqueue(r) != "queued" {
		l.mu.Unlock()
		return false
	}
	l.waiters[r.ID] = ready
	for l.dispatch() != "blocked" {
	}
	l.mu.Unlock()
	select {
	case <-ready:
		if ctx.Err() == nil {
			return true
		}
		l.ReleaseAndDispatch(r.ID)
		return false
	case <-ctx.Done():
		l.mu.Lock()
		for n, q := range l.queued {
			if q.ID == r.ID {
				l.queued = slices.Delete(l.queued, n, n+1)
				l.removeSourceIfEmpty(q.Source)
				delete(l.waiters, r.ID)
				l.mu.Unlock()
				return false
			}
		}
		l.mu.Unlock()
		l.ReleaseAndDispatch(r.ID)
		return false
	}
}
func (l *ConcurrencyLane) removeSourceIfEmpty(source string) {
	if slices.ContainsFunc(l.queued, func(q LaneRequest) bool { return q.Source == source }) {
		return
	}
	for n, value := range l.sourceRing {
		if value == source {
			l.sourceRing = slices.Delete(l.sourceRing, n, n+1)
			return
		}
	}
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
