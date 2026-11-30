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
// the given repository. A durable repository is authorized in any environment.
// A non-durable (in-memory QA) repository is authorized only under
// MOTCHI_ENV=development with the explicit MOTCHI_V2_QA_REPOSITORY=1
// acknowledgement. Every other composition fails closed: V2 stays disabled and
// its routes are not served.
func V2RepositoryAuthorized(cfg Config, repo V2Repository) bool {
	if repo == nil {
		return false
	}
	if _, ok := repo.(DurableV2Repository); ok {
		return true
	}
	return cfg.Environment == "development" && cfg.V2QARepository
}
