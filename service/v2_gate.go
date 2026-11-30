package service

// DurableV2Repository marks a V2Repository whose authoritative state survives a
// process restart: account identity, device binding, sessions, refresh
// predecessors and the durable accepted-time floor are persisted, and restore
// is reconciled against independently protected checkpoints before reopening
// admission. The owned in-memory QA adapter does not satisfy this marker.
// The concrete SQL implementation is BLOCKED (see docs/handoffs/S07.md).
type DurableV2Repository interface {
	V2Repository
	// durableV2Marker is satisfied only by a persistence-backed implementation.
	durableV2Marker()
}

// V2RepositoryAuthorized reports whether V2 routes and admission may start for
// the given repository composition. A durable repository is authorized in any
// environment. A non-durable (in-memory QA) repository is authorized only when
// the caller is the explicit QA fixture wiring (qa is true), under
// MOTCHI_ENV=development and with the explicit MOTCHI_V2_QA_REPOSITORY=1
// acknowledgement. The public handler never passes qa, so a non-durable
// repository fails closed there regardless of environment configuration.
// Every other composition fails closed: V2 stays disabled and its routes are
// not served.
func V2RepositoryAuthorized(cfg Config, repo V2Repository, qa bool) bool {
	if repo == nil {
		return false
	}
	if _, ok := repo.(DurableV2Repository); ok {
		return true
	}
	return qa && cfg.Environment == "development" && cfg.V2QARepository
}
