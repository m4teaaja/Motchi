# S07 local and isolated QA service

`service/cmd/svc` is the package's loopback-only durable V2 composition. It
serves only the pinned QA inventory, uses a TLS-verified primary PostgreSQL
connection and a distinct TLS-verified checkpoint PostgreSQL connection, and
keeps public HTTPS and internal health listeners on separate loopback ports.
It accepts only `MOTCHI_ENV=development` or `test`; it does not enable a
production release lane.

## Runtime inputs

Build with the repository-pinned Go toolchain from the `service` module:

```powershell
go build -trimpath -o svc.exe ./cmd/svc
```

Keep the dotenv file, certificate and key, two database clusters, signed
inventory export, denial journal, and spool directory outside the checkout.
Point `MOTCHI_ENV_FILE` at that external dotenv file. It supplies the existing
Discord and primary database fields plus these durable QA fields:

| Field | Purpose |
| --- | --- |
| `POSTGRES_TLS_ROOT_CA` | CA used to verify the primary database host identity |
| `CHECKPOINT_POSTGRES_HOST`, `CHECKPOINT_POSTGRES_PORT`, `CHECKPOINT_POSTGRES_DB`, `CHECKPOINT_POSTGRES_USER`, `CHECKPOINT_POSTGRES_PASSWORD` | Separate checkpoint-cluster connection |
| `CHECKPOINT_POSTGRES_TLS_ROOT_CA` | CA used to verify the checkpoint database host identity |
| `MOTCHI_AUDIT_JOURNAL` | Existing private journal file; its `.head` companion is also required |
| `MOTCHI_SPOOL_DIR` | Existing private directory for bounded response spooling |
| `MOTCHI_RELEASE_INVENTORY_DIR`, `MOTCHI_RELEASE_INDEX_SHA256` | Exact signed export and its operator-pinned `inventory-v1.json` digest |
| `MOTCHI_BIND_PUBLIC`, `MOTCHI_BIND_INTERNAL` | Distinct loopback `host:port` listeners |
| `MOTCHI_TLS_CERT_FILE`, `MOTCHI_TLS_KEY_FILE` | Certificate matching `MOTCHI_PUBLIC_URL` and its private key |
| `MOTCHI_INGRESS_CLIENT_CA_FILE` | Dedicated QA CA that issued the local ingress proxy client certificate |
| `MOTCHI_INGRESS_CLIENT_CERT_SHA256` | Lowercase SHA-256 pin of that exact proxy leaf certificate |
| `MOTCHI_V2_BINDING_KEY` | 32-byte service binding key as 64 lowercase hexadecimal characters |

The existing config loader also requires the QA Discord client, bot, guild and
role IDs, `MOTCHI_PUBLIC_URL`, its exact registered callback, and proof issuer
and audience. Keep all secrets in the external file or an approved secret
store. Do not copy values into command lines, repository files, logs or test
output. The configured origin must match the service certificate and the exact
HTTP `Host`; the public listener requires TLS itself. Any upstream proxy must
be qualified to preserve that host, TLS evidence and callback path without
trusting client-supplied forwarding headers before a route is attached.

## Authenticated loopback ingress

`serve` requires the ingress client CA and exact leaf-certificate pin. Its TLS
listener requires a verified client certificate, checks the leaf pin again at
the request boundary, and accepts only loopback peers. Every request must carry
one canonical IP in `X-Motchi-Client-IP`. Missing, duplicate, malformed, or
noncanonical values fail before route work. Standard `Forwarded`, `X-Forwarded-*`,
`X-Real-IP`, `True-Client-IP`, and `CF-Connecting-IP` headers are rejected.
Admission uses only that authenticated proxy assertion; direct `RemoteAddr`
fallback remains for local handler fixtures, not the durable `serve` command.

The upstream must itself have an approved source identity. For the private
Tailscale Serve seam, use its protected Unix socket, validate the Serve-set Host
and Proto, derive one client IP only from Tailscale's overwritten
`X-Forwarded-For`, remove incoming and upstream forwarding headers, then set
exactly one `X-Motchi-Client-IP`. Re-encrypt to the service's loopback TLS
listener with the dedicated pinned QA client certificate, exact `Host`, and
matching SNI. Protect the client key outside the checkout with owner-only
permissions. A loopback TCP hop alone is not a trusted source boundary.

This service-side check does not qualify the actual proxy or public routing.
The recorded private probe used a TLS echo process, not `svc serve`; Q08
distinct-source isolation and Q09 composed limits remain blocked until the
actual hop is reviewed and exercised. Keep the existing Funnel 443 `/` route
unchanged. This configuration creates no Tailscale or Funnel route. A future
route plan must enumerate the required Discord/device/session paths and the
`/v1/releases/metadata/` and `/v1/releases/targets/` paths, keep health and
admin routes separate, and include rollback. The browser-reachable Discord
callback requires separate review.

## One-time local setup

Use a distinct primary cluster and checkpoint cluster with separate storage,
maintenance owners and TLS endpoints. The checkpoint database must pre-create
the non-login `motchi_checkpoint_owner`, `motchi_checkpoint_runtime`, and a
migration login that is permitted to `SET ROLE motchi_checkpoint_owner`.
Apply the checkpoint schema with that migration login; the schema grants the
runtime role only `EXECUTE` on the fixed-definer `load_state` and
`advance_state` functions. Do not grant the service login DML on
`motchi_checkpoint.state`.
Configuration loading rejects identical normalized host and port pairs even
when the two connection strings name different databases; a separate database
inside one PostgreSQL engine does not satisfy this failure-domain boundary.

The primary cluster needs a separate schema owner and a runtime role. Apply
primary migrations as the schema owner. Then grant the runtime role only the
table privileges needed by the adapter: read/write account and device state,
read/write V2 account, token, tombstone, and Discord claim rows, consume support
decisions, read/append the audit chain and update its local head, and read/update
the singleton service state. Keep DDL, table ownership, audit pruning and
maintenance with separate operator roles. Keep exactly one service process
attached to a journal/checkpoint pair.

Provision the initial journal files once in an owner-only external directory:

```powershell
./svc.exe init-journal C:\motchi-qa\audit.jsonl
```

This command creates an empty journal and its canonical generation-zero
`.head`, refuses existing files, requires an absolute path outside the
checkout, and requires an owner-only directory on Unix. Run it only against a
new disposable QA state directory after the independent checkpoint schema is
initialized to its zero state.

Run migrations with separately authorized migration credentials supplied by
the external config, then replace those credentials with restricted runtime
credentials before starting the service:

```powershell
./svc.exe migrate-primary
./svc.exe migrate-checkpoint
./svc.exe serve
```

`migrate-checkpoint` uses `SET LOCAL ROLE motchi_checkpoint_owner`; the runtime
credential must not be used for DDL and must not be a member of the owner role.
The checkpoint schema is not migrated automatically by `serve`. `serve` fails
closed if schema, TLS identity, file custody, pinned inventory, signature
verification, checkpoint state, journal recovery, or exact role composition
does not validate.

Internal health exposes `/livez` and `/readyz` on `MOTCHI_BIND_INTERNAL` only.
Public service paths are available only after durable recovery, signed
inventory activation, the write-once inventory digest pin, and Discord V2
composition all succeed. The command does not edit Tailscale, Funnel, a proxy,
or any system service. Keep the existing root and health routes unchanged until
the actual upstream host/TLS behavior is verified and an independent reviewer
has approved an exact-path route plan with rollback.

## Scope and evidence

This lane is for disposable development/test data on isolated QA infrastructure.
It is not a production deployment, is not a public release, and does not
authorize Stable or Beta. Keep release keys, test Discord credentials, signed
exports and database passwords out of this checkout. The real PostgreSQL
restart/recovery integration test is opt-in through
`MOTCHI_PG_TEST_BIN`; see `tests/integration/service` for its exact command.
That harness uses its `postgres` connection only to migrate and simulate a
primary-only restore. V2 application transactions and restart reconciliation
run with the separately created restricted `motchi_primary_runtime` role; the
test rejects schema DDL and migration-metadata privileges for that role. The
checkpoint runtime role is separately checked for denied table DML.
CT600 package, isolated PostgreSQL 18.7, and restart/restore qualification
evidence is recorded in `POSTGRES_PACKAGE_QUALIFICATION.md`; this does not
authorize execution of the staged service binary or public callback routing.
