-- Durable Discord V2 state. Device/account epochs share the existing account
-- row so the audited legacy admin boundary cannot leave V2 credentials live.
ALTER TABLE public.v2_audit_checkpoint
 ADD COLUMN IF NOT EXISTS prefix_sequence bigint NOT NULL DEFAULT 0,
 ADD COLUMN IF NOT EXISTS prefix_event_id bigint NOT NULL DEFAULT 0,
 ADD COLUMN IF NOT EXISTS prefix_hash bytea NOT NULL DEFAULT decode(repeat('00',32),'hex');

DO $$ DECLARE current_sequence bigint; current_hash bytea; BEGIN
 SELECT sequence,event_hash INTO STRICT current_sequence,current_hash
 FROM public.v2_audit_checkpoint WHERE singleton;
 IF current_sequence > 0 AND NOT EXISTS (
  SELECT 1 FROM public.v2_audit_events WHERE sequence = 1
   AND previous_hash = decode(repeat('00',32),'hex')
 ) THEN
  RAISE EXCEPTION 'existing audit prefix cannot be reconstructed; restore from its protected checkpoint before upgrading';
 END IF;
 IF current_sequence = 0 AND (current_hash <> decode(repeat('00',32),'hex') OR
  EXISTS (SELECT 1 FROM public.v2_audit_events)) THEN
  RAISE EXCEPTION 'empty audit head conflicts with existing events';
 END IF;
END $$;

DO $$ BEGIN
 IF NOT EXISTS (SELECT 1 FROM pg_catalog.pg_constraint WHERE conname='v2_audit_checkpoint_prefix_order' AND conrelid='public.v2_audit_checkpoint'::regclass) THEN
  ALTER TABLE public.v2_audit_checkpoint ADD CONSTRAINT v2_audit_checkpoint_prefix_order
   CHECK(prefix_sequence >= 0 AND prefix_event_id >= prefix_sequence AND octet_length(prefix_hash)=32);
 END IF;
END $$;

CREATE OR REPLACE FUNCTION public.motchi_prune_v2_audit(
 boundary bigint, boundary_hash bytea, trusted_head bigint, trusted_hash bytea
) RETURNS integer
 LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
DECLARE cursor_seq bigint;
DECLARE cursor_id bigint;
DECLARE cursor_hash bytea;
DECLARE head_seq bigint;
DECLARE head_id bigint;
DECLARE head_hash bytea;
DECLARE row_record record;
DECLARE removed integer;
BEGIN
 PERFORM pg_advisory_xact_lock(774118205);
 SELECT sequence,event_id,event_hash,prefix_sequence,prefix_event_id,prefix_hash
 INTO STRICT head_seq,head_id,head_hash,cursor_seq,cursor_id,cursor_hash
 FROM public.v2_audit_checkpoint WHERE singleton;
 IF boundary IS NULL OR boundary_hash IS NULL OR trusted_head IS NULL OR trusted_hash IS NULL
  OR boundary <= cursor_seq OR boundary - cursor_seq > 1000 OR boundary > trusted_head
  OR head_seq <> trusted_head OR head_hash <> trusted_hash
  OR (trusted_head > cursor_seq AND NOT EXISTS (SELECT 1 FROM public.v2_audit_events WHERE sequence = trusted_head AND event_hash = trusted_hash))
  OR EXISTS (SELECT 1 FROM public.v2_audit_events WHERE sequence > trusted_head) THEN
  RAISE EXCEPTION 'invalid independently verified audit checkpoints';
 END IF;
 FOR row_record IN SELECT sequence,event_id,previous_hash,event_hash,created_at FROM public.v2_audit_events
  WHERE sequence > cursor_seq AND sequence <= boundary ORDER BY sequence LOOP
  IF row_record.sequence <> cursor_seq + 1 OR row_record.event_id <= cursor_id OR row_record.previous_hash <> cursor_hash
   OR row_record.created_at > statement_timestamp() - interval '2160 hours' THEN
   RAISE EXCEPTION 'invalid audit prefix';
  END IF;
  cursor_seq := row_record.sequence;
  cursor_hash := row_record.event_hash;
  cursor_id := row_record.event_id;
 END LOOP;
 IF cursor_seq <> boundary OR cursor_hash <> boundary_hash THEN
  RAISE EXCEPTION 'audit boundary mismatch';
 END IF;
 UPDATE public.v2_audit_checkpoint SET prefix_sequence=boundary,prefix_event_id=cursor_id,prefix_hash=boundary_hash WHERE singleton;
 DELETE FROM public.v2_audit_events WHERE sequence <= boundary;
 GET DIAGNOSTICS removed = ROW_COUNT;
 RETURN removed;
END;
$$;
REVOKE ALL ON FUNCTION public.motchi_prune_v2_audit(bigint,bytea,bigint,bytea) FROM PUBLIC;

ALTER TABLE public.accounts
 ADD COLUMN IF NOT EXISTS device_epoch bigint NOT NULL DEFAULT 1 CHECK(device_epoch > 0);

CREATE TABLE public.v2_accounts (
 account_id text PRIMARY KEY REFERENCES public.accounts(discord_id),
 state jsonb NOT NULL CHECK(octet_length(convert_to(state::text,'UTF8')) BETWEEN 2 AND 16384),
 updated_at timestamptz NOT NULL DEFAULT statement_timestamp()
);

CREATE TABLE public.v2_tokens (
 token_digest bytea PRIMARY KEY CHECK(octet_length(token_digest)=32),
 account_id text NOT NULL REFERENCES public.v2_accounts(account_id) ON DELETE CASCADE,
 kind smallint NOT NULL CHECK(kind IN (1,2)),
 slot smallint NOT NULL CHECK(slot BETWEEN 0 AND 2),
 expires_at timestamptz NOT NULL,
 CHECK(kind=1 OR slot=0),
 UNIQUE(account_id,kind,slot)
);
CREATE INDEX v2_tokens_expiry ON public.v2_tokens(expires_at,token_digest);

CREATE TABLE public.v2_token_tombstones (
 token_digest bytea PRIMARY KEY CHECK(octet_length(token_digest)=32),
 account_id text NOT NULL,
 kind smallint NOT NULL CHECK(kind IN (1,2)),
 retired_at timestamptz NOT NULL
);
CREATE INDEX v2_token_tombstones_account ON public.v2_token_tombstones(account_id,retired_at,token_digest);

CREATE TABLE public.v2_discord_claims (
 claim_id varchar(64) PRIMARY KEY,
 state varchar(64) NOT NULL UNIQUE,
 epoch varchar(64) NOT NULL,
 expires_at timestamptz NOT NULL,
 phase smallint NOT NULL,
 start_digest bytea CHECK(start_digest IS NULL OR octet_length(start_digest)=32),
 browser_digest bytea CHECK(browser_digest IS NULL OR octet_length(browser_digest)=32),
 payload bytea NOT NULL CHECK(octet_length(payload) BETWEEN 1 AND 8192),
 created_at timestamptz NOT NULL DEFAULT statement_timestamp()
);
CREATE UNIQUE INDEX v2_discord_claim_start ON public.v2_discord_claims(start_digest) WHERE start_digest IS NOT NULL;
CREATE UNIQUE INDEX v2_discord_claim_browser ON public.v2_discord_claims(browser_digest) WHERE browser_digest IS NOT NULL;
CREATE INDEX v2_discord_claim_expiry ON public.v2_discord_claims(expires_at,claim_id);

CREATE TABLE public.v2_service_state (
 singleton boolean PRIMARY KEY CHECK(singleton),
 accepted_at timestamptz NOT NULL DEFAULT '0001-01-01 00:00:00+00',
 reconciled boolean NOT NULL DEFAULT false
);
INSERT INTO public.v2_service_state(singleton) VALUES(true);
