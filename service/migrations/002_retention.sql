CREATE INDEX IF NOT EXISTS device_challenges_expiry ON device_challenges(expires_at,id);
CREATE INDEX IF NOT EXISTS access_sessions_expiry ON access_sessions(expires_at,token_digest);
CREATE INDEX IF NOT EXISTS refresh_tokens_expiry ON refresh_tokens(expires_at,token_digest);
CREATE TABLE public.audit_checkpoint (
 singleton boolean PRIMARY KEY CHECK(singleton),
 sequence bigint NOT NULL,
 event_hash text NOT NULL CHECK(length(event_hash)=64)
);
CREATE OR REPLACE FUNCTION public.motchi_audit_immutable() RETURNS trigger LANGUAGE plpgsql AS $$
BEGIN
 IF TG_OP = 'DELETE' AND current_user = pg_get_userbyid(
     (SELECT relowner FROM pg_class WHERE oid = TG_RELID)) THEN
  RETURN OLD;
 END IF;
 RAISE EXCEPTION 'audit events are append only';
END;
$$;
CREATE FUNCTION public.motchi_prune_audit(batch integer) RETURNS integer
 LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
DECLARE
 boundary bigint;
 boundary_hash text;
 removed integer;
BEGIN
 IF batch IS NULL OR batch < 1 OR batch > 1000 THEN
  RAISE EXCEPTION 'invalid audit batch';
 END IF;
 PERFORM pg_advisory_xact_lock(774118204);
 -- Delete only a contiguous prefix, even if timestamps came from a clock
 -- that moved backward or transactions acquired the chain lock out of order.
 SELECT sequence, event_hash::text INTO boundary, boundary_hash
 FROM (
  SELECT sequence, event_hash, bool_and(created_at <= statement_timestamp() - interval '90 days')
     OVER (ORDER BY sequence) AS old_prefix
  FROM (SELECT sequence, event_hash, created_at FROM public.audit_events ORDER BY sequence LIMIT batch) first_events
 ) candidates
 WHERE old_prefix ORDER BY sequence DESC LIMIT 1;
 IF boundary IS NULL THEN
  RETURN 0;
 END IF;
 DELETE FROM public.audit_events WHERE sequence <= boundary;
 GET DIAGNOSTICS removed = ROW_COUNT;
 INSERT INTO public.audit_checkpoint(singleton,sequence,event_hash) VALUES(true,boundary,boundary_hash)
 ON CONFLICT(singleton) DO UPDATE SET sequence=EXCLUDED.sequence,event_hash=EXCLUDED.event_hash;
 RETURN removed;
END;
$$;
REVOKE ALL ON FUNCTION public.motchi_prune_audit(integer) FROM PUBLIC;
