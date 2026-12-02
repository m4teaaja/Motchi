# CT600 PostgreSQL 18.7 Isolated QA Qualification

**Date:** 2026-12-02
**Scope:** disposable CT600 QA only; no package installation or system service
**Result:** PostgreSQL 18.7 isolated migration, privilege, restart, and recovery checks passed.

## Package provenance

The CT600 package database identified Arch Linux `extra` packages for x86_64.
Packages were downloaded with `pacman -Sw` into the service-owned directory
`/srv/motchi/s07-qa/packages/archlinux-18.7`, using the configured Arch
`PackageRequired` and `PackageTrustedOnly` signature policy. `pacman-key
--verify <package>.sig <package>` reported a good detached signature for each
archive. SHA-256 values below are from the staged archive bytes:

| Package | SHA-256 | Signing key |
| --- | --- | --- |
| `postgresql-18.7-1-x86_64.pkg.tar.zst` | `e3957943218cd6559225388aa2a7ff1c41bf903cb27e1c8656069f8c3d634f36` | Jan Alexander Steffens, `83BC8889351B5DEBBB68416EB8AC08600F108CDF` |
| `postgresql-libs-18.7-1-x86_64.pkg.tar.zst` | `a56674d4d04edfab5f7defd410bee3d11b9a1ed27042fe979c831319997bb49f` | Jan Alexander Steffens, `83BC8889351B5DEBBB68416EB8AC08600F108CDF` |
| `liburing-2.15-1-x86_64.pkg.tar.zst` | `ceaf9e41bcd5cb06efcffbc90a39628b7a5cae5490c5e6db810a792450070ad2` | David Runge, `62CC73F884E52957B2FDD8839B7A287D9A2EC608` |
| `libxslt-1.1.45-3-x86_64.pkg.tar.zst` | `755ed3949fabdba7ddce286d0d8608fbb7edbb213414712217de8d7583e6cc86` | Jan Alexander Steffens, `83BC8889351B5DEBBB68416EB8AC08600F108CDF` |
| `llvm-libs-23.1.5-1-x86_64.pkg.tar.zst` | `5c9613f1d807d4f5b0d9ae9d70163026732ce12934b9d891d28922036ccebdcb` | Leonidas Spyropoulos, `2191B89431BAC0A8B96DE93D244740D17C7FD0EC` |
| `numactl-2.0.19-1-x86_64.pkg.tar.zst` | `699bce74daee11fa49de93999ba4e023f132bc51a7768dec845b2979d54f367d` | David Runge, `62CC73F884E52957B2FDD8839B7A287D9A2EC608` |

The package archives were extracted without running package install scripts to
`/srv/motchi/s07-qa/runtime/pgsql-18.7`. `ldd` resolved every PostgreSQL
binary dependency; PostgreSQL-specific `liburing` and `libnuma` resolved from
that scoped extraction and the remaining system libraries from CT600. No
packages were installed into the CT package database: `pacman -Q postgresql`
reported that the package was not found. No system PostgreSQL account, global
service, or package-manager configuration was added. The temporary clusters
contained only disposable database roles and data.

## Engine and recovery checks

The verified package tree was copied into a private, temporary test directory
and run as the existing unprivileged `nobody` identity. Two clusters used
separate temporary data roots and loopback-only ports 55440 and 55441. Both
`initdb` operations succeeded; both servers started; `psql` returned
PostgreSQL 18.7 from each. The listeners were observed only on `127.0.0.1` and
`::1`.

A temporary qualification helper built with the pinned Go 1.27.4 toolchain
from service source revision
`286bbee4e7c5a523fefba343950411220823a5a0` used the service's PostgreSQL
adapters to:

- apply all primary migrations with `PostgresStore.Migrate` and the separate
  checkpoint migration with `PostgresCheckpointStore.Migrate`;
- confirm the primary runtime login had no public schema `CREATE` privilege
  and no migration metadata `INSERT` privilege, and the checkpoint runtime
  login could not update checkpoint tables directly;
- initialize an empty durable service, commit one disposable audit event, and
  verify the distinct checkpoint cluster advanced to audit sequence 1;
- stop and restart both clusters, reopen the stores, and successfully
  reconcile the service state; and
- simulate a primary-only logical restore by truncating the primary audit
  events and resetting its audit anchor and accepted-time state. Initialization
  failed closed while the independently restarted checkpoint still held
  sequence 1.

The test did not create or load a release inventory, run `svc serve`, contact
Discord, or open a public listener. Database connections in this package-only
qualification used `sslmode=disable` over loopback and temporary local `trust`
authentication; this verifies PostgreSQL 18.7 engine and SQL compatibility,
not CT600 TLS or service deployment. The primary-only restore was a logical
image reset, not a physical backup/WAL restore. Separate-cluster TLS and the
service executable lifecycle were exercised in the opt-in local PostgreSQL
17.12 integration run recorded in the S07 handoff.

The throwaway helper source and Linux binary are retained in the ignored
`service/out/s07-pg18-qualification/` workspace directory for review, not as a
shipping target. Source SHA-256:
`c02da3dbe2b9ac4a840cf6c069c9446f7f82550c50ed1a8b9f15b560b38db774`; built
helper SHA-256:
`84d870ccff3b5c9228e8e47665f13603ea70457ae88d5c07dc120875067cda13`, length
12,718,240 bytes. The helper's Go build information reports Linux/amd64,
`CGO_ENABLED=0`, `vcs.modified=false`, and the source revision above.

Both clusters were stopped cleanly; `pg_ctl status`, listener checks, and
process checks confirmed no test server remained. The temporary `/tmp` test
root and copied helper were removed. The signed package archives and extracted
server tree remain only in the private S07 QA directories for possible later
deployment qualification.

## Deployment gate

The staged service executable remains at
`/srv/motchi/s07-qa/artifacts/motchi-svc`, root-owned mode `0700`, SHA-256
`d7965030252700951590d96dc04b9bb10d1ead35873377c5aa9b1b0c41b62cbd`, length
14,897,312 bytes. It was not executed on CT600. The existing public callback,
Funnel 443 route, root handler, and unrelated services remain unchanged.
Public callback routing and login remain blocked until an eligible exact
Q01/Q12 inventory and independent review are available.
