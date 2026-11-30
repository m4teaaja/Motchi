CREATE TABLE IF NOT EXISTS accounts (
 discord_id text PRIMARY KEY CHECK(length(discord_id) BETWEEN 1 AND 32),
 disabled boolean NOT NULL DEFAULT false,
 epoch bigint NOT NULL DEFAULT 1,
 created_at timestamptz NOT NULL DEFAULT now()
);
CREATE TABLE IF NOT EXISTS devices (
 device_id char(32) PRIMARY KEY,
 account_id text NOT NULL UNIQUE REFERENCES accounts(discord_id),
 public_key bytea NOT NULL CHECK(octet_length(public_key)=32),
 hwid_signal char(64),
 hwid_reset_pending boolean NOT NULL DEFAULT false,
 revoked boolean NOT NULL DEFAULT false,
 registered_at timestamptz NOT NULL
);
CREATE TABLE IF NOT EXISTS device_challenges (
 id varchar(64) PRIMARY KEY,
 nonce bytea NOT NULL CHECK(octet_length(nonce)=32),
 state varchar(64) NOT NULL,
 expires_at timestamptz NOT NULL
);
CREATE TABLE IF NOT EXISTS access_sessions (
 token_digest bytea PRIMARY KEY CHECK(octet_length(token_digest)=32),
 account_id text NOT NULL REFERENCES accounts(discord_id),
 device_id char(32) NOT NULL REFERENCES devices(device_id),
 epoch bigint NOT NULL,
 expires_at timestamptz NOT NULL,
 revoked boolean NOT NULL DEFAULT false,
 created_at timestamptz NOT NULL DEFAULT now()
);
CREATE INDEX IF NOT EXISTS access_sessions_live ON access_sessions(account_id,expires_at) WHERE revoked=false;
CREATE TABLE IF NOT EXISTS refresh_tokens (
 token_digest bytea PRIMARY KEY CHECK(octet_length(token_digest)=32),
 account_id text NOT NULL REFERENCES accounts(discord_id),
 device_id char(32) NOT NULL REFERENCES devices(device_id),
 generation bigint NOT NULL,
 expires_at timestamptz NOT NULL,
 revoked boolean NOT NULL DEFAULT false,
 created_at timestamptz NOT NULL DEFAULT now()
);
CREATE UNIQUE INDEX IF NOT EXISTS refresh_tokens_one_live_device ON refresh_tokens(device_id) WHERE revoked=false;
CREATE TABLE IF NOT EXISTS audit_events (
 sequence bigserial PRIMARY KEY,
 request_id char(32),
 actor text NOT NULL,
 action text NOT NULL,
 outcome text NOT NULL,
 details text NOT NULL,
 previous_hash char(64) NOT NULL DEFAULT '',
 event_hash char(64) NOT NULL,
 created_at timestamptz NOT NULL DEFAULT now()
);
CREATE FUNCTION motchi_audit_immutable() RETURNS trigger LANGUAGE plpgsql AS $$
BEGIN RAISE EXCEPTION 'audit events are append only'; END;
$$;
DROP TRIGGER IF EXISTS motchi_audit_no_update ON audit_events;
CREATE TRIGGER motchi_audit_no_update BEFORE UPDATE OR DELETE ON audit_events FOR EACH ROW EXECUTE FUNCTION motchi_audit_immutable();
