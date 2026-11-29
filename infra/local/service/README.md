# Local service persistence fixture

This Compose file provisions only a localhost PostgreSQL database for disposable tests. It requires an owner-approved digest-pinned PostgreSQL image and a disposable password file outside the repository. This session did not start the database or connect to any service.

`service.PostgresStore` uses only `database/sql`; this repository does not yet approve or include a PostgreSQL driver. Until the steward approves a pinned driver and its full dependency/license set, live migrations, durable-store integration tests and CT 600 deployment are blocked. The repository adapter can be supplied by the approved composition layer after that decision.

The current in-process admission limits are not coordinated across replicas. Keep any future local composition to one service replica until distributed quotas are designed and qualified. Public and internal health handlers are separate; the future composition must bind them on distinct listeners. Configuration and secrets must be supplied through files or environment outside this repository.
