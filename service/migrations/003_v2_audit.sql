-- HTTP V2 ledger. Service identity/release state and these records commit in
-- the same transaction. No request telemetry is stored here.
CREATE TABLE public.v2_audit_checkpoint (
 singleton boolean PRIMARY KEY CHECK(singleton),
 sequence bigint NOT NULL CHECK(sequence >= 0),
 event_id bigint NOT NULL CHECK(event_id >= sequence),
 event_hash bytea NOT NULL CHECK(octet_length(event_hash) = 32)
);
INSERT INTO public.v2_audit_checkpoint VALUES(true, 0, 0, decode(repeat('00',32),'hex'));

CREATE TABLE public.v2_audit_events (
 sequence bigint PRIMARY KEY CHECK(sequence > 0),
 event_id bigint NOT NULL UNIQUE CHECK(event_id > 0),
 event_body bytea NOT NULL CHECK(octet_length(event_body) BETWEEN 1 AND 4096),
 previous_hash bytea NOT NULL CHECK(octet_length(previous_hash) = 32),
 event_hash bytea NOT NULL CHECK(octet_length(event_hash) = 32),
 created_at timestamptz NOT NULL,
 CHECK((convert_from(event_body,'UTF8')::jsonb->>'ID')::bigint IS NOT DISTINCT FROM event_id),
 CHECK((convert_from(event_body,'UTF8')::jsonb->>'At')::timestamptz IS NOT DISTINCT FROM created_at),
 CHECK(event_hash = sha256(convert_to('motchi.audit.v2','UTF8') || decode('00','hex') || previous_hash || event_body))
);
CREATE TRIGGER motchi_v2_audit_immutable BEFORE UPDATE OR DELETE ON public.v2_audit_events
 FOR EACH ROW EXECUTE FUNCTION public.motchi_audit_immutable();

-- Keep both supplied anchors independently of the restored primary. The
-- maintenance role may call this only with externally verified checkpoints
-- and after reconciling the independent journal against exact event IDs.
CREATE FUNCTION public.motchi_prune_v2_audit(
 boundary bigint, boundary_hash bytea, trusted_head bigint, trusted_hash bytea
) RETURNS integer
 LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
DECLARE
 cursor_seq bigint;
 cursor_id bigint;
 cursor_hash bytea;
 row_record record;
 removed integer;
BEGIN
 PERFORM pg_advisory_xact_lock(774118205);
 SELECT sequence,event_id,event_hash INTO STRICT cursor_seq,cursor_id,cursor_hash FROM public.v2_audit_checkpoint WHERE singleton;
 IF boundary IS NULL OR boundary_hash IS NULL OR trusted_head IS NULL OR trusted_hash IS NULL
  OR boundary <= cursor_seq OR boundary - cursor_seq > 1000 OR boundary > trusted_head
  OR NOT EXISTS (SELECT 1 FROM public.v2_audit_events WHERE sequence = trusted_head AND event_hash = trusted_hash)
  OR EXISTS (SELECT 1 FROM public.v2_audit_events WHERE sequence > trusted_head) THEN
  RAISE EXCEPTION 'invalid independently verified audit checkpoints';
 END IF;
 FOR row_record IN SELECT sequence,event_id,previous_hash,event_hash,created_at FROM public.v2_audit_events
  WHERE sequence <= boundary ORDER BY sequence LOOP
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
 UPDATE public.v2_audit_checkpoint SET sequence = boundary, event_id = cursor_id, event_hash = boundary_hash WHERE singleton;
 DELETE FROM public.v2_audit_events WHERE sequence <= boundary;
 GET DIAGNOSTICS removed = ROW_COUNT;
 RETURN removed;
END;
$$;
REVOKE ALL ON FUNCTION public.motchi_prune_v2_audit(bigint,bytea,bigint,bytea) FROM PUBLIC;
