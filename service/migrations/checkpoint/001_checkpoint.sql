CREATE SCHEMA IF NOT EXISTS motchi_checkpoint;
REVOKE ALL ON SCHEMA motchi_checkpoint FROM PUBLIC;

CREATE TABLE IF NOT EXISTS motchi_checkpoint.state (
 singleton boolean PRIMARY KEY CHECK(singleton),
 journal_generation bigint NOT NULL CHECK(journal_generation >= 0),
 journal_sequence bigint NOT NULL CHECK(journal_sequence >= 0),
 journal_event_id bigint NOT NULL CHECK(journal_event_id >= journal_sequence),
 journal_hash bytea NOT NULL CHECK(octet_length(journal_hash)=32),
 journal_retired_sequence bigint NOT NULL CHECK(journal_retired_sequence >= 0),
 journal_retired_event_id bigint NOT NULL CHECK(journal_retired_event_id >= journal_retired_sequence),
 journal_retired_hash bytea NOT NULL CHECK(octet_length(journal_retired_hash)=32),
 audit_prefix_sequence bigint NOT NULL CHECK(audit_prefix_sequence >= 0),
 audit_prefix_event_id bigint NOT NULL CHECK(audit_prefix_event_id >= audit_prefix_sequence),
 audit_prefix_hash bytea NOT NULL CHECK(octet_length(audit_prefix_hash)=32),
 audit_head_sequence bigint NOT NULL CHECK(audit_head_sequence >= audit_prefix_sequence),
 audit_head_event_id bigint NOT NULL CHECK(audit_head_event_id >= audit_head_sequence),
 audit_head_hash bytea NOT NULL CHECK(octet_length(audit_head_hash)=32),
 audit_last_event_id bigint NOT NULL CHECK(audit_last_event_id >= audit_head_event_id),
 accepted_floor timestamptz NOT NULL,
 inventory_pin text NOT NULL DEFAULT '',
 CHECK((journal_sequence=0)=(journal_event_id=0)),
 CHECK((journal_sequence=0)=(journal_hash=decode(repeat('00',32),'hex'))),
 CHECK((journal_retired_sequence=0)=(journal_retired_event_id=0)),
 CHECK((journal_retired_sequence=0)=(journal_retired_hash=decode(repeat('00',32),'hex'))),
 CHECK((audit_prefix_sequence=0)=(audit_prefix_event_id=0)),
 CHECK((audit_prefix_sequence=0)=(audit_prefix_hash=decode(repeat('00',32),'hex'))),
 CHECK((audit_head_sequence=0)=(audit_head_event_id=0)),
 CHECK((audit_head_sequence=0)=(audit_head_hash=decode(repeat('00',32),'hex')))
);
INSERT INTO motchi_checkpoint.state(
 singleton,journal_generation,journal_sequence,journal_event_id,journal_hash,
 journal_retired_sequence,journal_retired_event_id,journal_retired_hash,
 audit_prefix_sequence,audit_prefix_event_id,audit_prefix_hash,
 audit_head_sequence,audit_head_event_id,audit_head_hash,audit_last_event_id,accepted_floor
) VALUES(
 true,0,0,0,decode(repeat('00',32),'hex'),0,0,decode(repeat('00',32),'hex'),
 0,0,decode(repeat('00',32),'hex'),0,0,decode(repeat('00',32),'hex'),0,
 '0001-01-01 00:00:00+00'
) ON CONFLICT(singleton) DO NOTHING;

ALTER TABLE motchi_checkpoint.state ADD COLUMN IF NOT EXISTS inventory_pin text NOT NULL DEFAULT '';
DO $$ BEGIN
 IF NOT EXISTS (SELECT 1 FROM pg_catalog.pg_constraint WHERE conname='checkpoint_inventory_pin_format' AND conrelid='motchi_checkpoint.state'::regclass) THEN
  ALTER TABLE motchi_checkpoint.state ADD CONSTRAINT checkpoint_inventory_pin_format CHECK(inventory_pin='' OR inventory_pin ~ '^[0-9a-f]{64}$');
 END IF;
END $$;

CREATE OR REPLACE FUNCTION motchi_checkpoint.state_document() RETURNS jsonb
 LANGUAGE sql SECURITY DEFINER SET search_path = pg_catalog, motchi_checkpoint, pg_temp AS $$
 SELECT jsonb_build_object(
  'journal',jsonb_build_object('generation',journal_generation,'head',jsonb_build_object('sequence',journal_sequence,'eventId',journal_event_id,'digest',encode(journal_hash,'hex')),
   'retired',jsonb_build_object('sequence',journal_retired_sequence,'eventId',journal_retired_event_id,'digest',encode(journal_retired_hash,'hex'))),
  'audit',jsonb_build_object('prefix',jsonb_build_object('sequence',audit_prefix_sequence,'eventId',audit_prefix_event_id,'digest',encode(audit_prefix_hash,'hex')),
   'head',jsonb_build_object('sequence',audit_head_sequence,'eventId',audit_head_event_id,'digest',encode(audit_head_hash,'hex')),'lastEventId',audit_last_event_id),
  'acceptedAt',to_char(accepted_floor AT TIME ZONE 'UTC','YYYY-MM-DD"T"HH24:MI:SS.US"Z"'),
  'inventoryPin',inventory_pin
 ) FROM motchi_checkpoint.state WHERE singleton
$$;

CREATE OR REPLACE FUNCTION motchi_checkpoint.load_state() RETURNS jsonb
 LANGUAGE sql SECURITY DEFINER SET search_path = pg_catalog, motchi_checkpoint, pg_temp AS $$
 SELECT motchi_checkpoint.state_document()
$$;

CREATE OR REPLACE FUNCTION motchi_checkpoint.advance_state(expected jsonb, next jsonb) RETURNS boolean
 LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog, motchi_checkpoint, pg_temp AS $$
DECLARE current_state jsonb;
row_state motchi_checkpoint.state%ROWTYPE;
old_j jsonb; new_j jsonb; old_a jsonb; new_a jsonb;
old_head jsonb; new_head jsonb; old_prefix jsonb; new_prefix jsonb;
BEGIN
 IF jsonb_typeof(expected) <> 'object' OR (SELECT count(*) FROM jsonb_object_keys(expected)) <> 4
  OR jsonb_typeof(next) <> 'object' OR (SELECT count(*) FROM jsonb_object_keys(next)) <> 4 THEN
  RAISE EXCEPTION 'invalid checkpoint document';
 END IF;
 SELECT * INTO STRICT row_state FROM motchi_checkpoint.state WHERE singleton FOR UPDATE;
 SELECT jsonb_build_object(
  'journal',jsonb_build_object('generation',row_state.journal_generation,'head',jsonb_build_object('sequence',row_state.journal_sequence,'eventId',row_state.journal_event_id,'digest',encode(row_state.journal_hash,'hex')),
   'retired',jsonb_build_object('sequence',row_state.journal_retired_sequence,'eventId',row_state.journal_retired_event_id,'digest',encode(row_state.journal_retired_hash,'hex'))),
  'audit',jsonb_build_object('prefix',jsonb_build_object('sequence',row_state.audit_prefix_sequence,'eventId',row_state.audit_prefix_event_id,'digest',encode(row_state.audit_prefix_hash,'hex')),
   'head',jsonb_build_object('sequence',row_state.audit_head_sequence,'eventId',row_state.audit_head_event_id,'digest',encode(row_state.audit_head_hash,'hex')),'lastEventId',row_state.audit_last_event_id),
  'acceptedAt',to_char(row_state.accepted_floor AT TIME ZONE 'UTC','YYYY-MM-DD"T"HH24:MI:SS.US"Z"'),
  'inventoryPin',row_state.inventory_pin
 ) INTO current_state;
 IF current_state IS DISTINCT FROM expected THEN RETURN false; END IF;
 old_j := current_state->'journal'; new_j := next->'journal';
 old_a := current_state->'audit'; new_a := next->'audit';
 IF new_j IS NULL OR new_a IS NULL OR next->>'acceptedAt' IS NULL OR next->>'inventoryPin' IS NULL
  OR (next->>'acceptedAt')::timestamptz < row_state.accepted_floor THEN RAISE EXCEPTION 'checkpoint rollback'; END IF;
 IF jsonb_typeof(new_j) <> 'object' OR (SELECT count(*) FROM jsonb_object_keys(new_j)) <> 3
  OR jsonb_typeof(new_j->'head') <> 'object' OR (SELECT count(*) FROM jsonb_object_keys(new_j->'head')) <> 3
  OR jsonb_typeof(new_j->'retired') <> 'object' OR (SELECT count(*) FROM jsonb_object_keys(new_j->'retired')) <> 3
  OR jsonb_typeof(new_a) <> 'object' OR (SELECT count(*) FROM jsonb_object_keys(new_a)) <> 3
  OR jsonb_typeof(new_a->'head') <> 'object' OR (SELECT count(*) FROM jsonb_object_keys(new_a->'head')) <> 3
  OR jsonb_typeof(new_a->'prefix') <> 'object' OR (SELECT count(*) FROM jsonb_object_keys(new_a->'prefix')) <> 3 THEN
  RAISE EXCEPTION 'invalid checkpoint shape';
 END IF;
 IF (row_state.inventory_pin <> '' AND next->>'inventoryPin' <> row_state.inventory_pin)
  OR (next->>'inventoryPin' <> '' AND next->>'inventoryPin' !~ '^[0-9a-f]{64}$') THEN
  RAISE EXCEPTION 'inventory pin is immutable';
 END IF;
 IF (new_j->>'generation')::bigint = row_state.journal_generation THEN
  IF (new_j->'head'->>'sequence')::bigint < row_state.journal_sequence
   OR (new_j->'head'->>'eventId')::bigint < row_state.journal_event_id
   OR new_j->'retired' IS DISTINCT FROM old_j->'retired'
   OR ((new_j->'head'->>'sequence')::bigint = row_state.journal_sequence AND new_j->'head' IS DISTINCT FROM old_j->'head') THEN
   RAISE EXCEPTION 'journal checkpoint rollback';
  END IF;
  IF ((new_j->'head'->>'sequence')::bigint > row_state.journal_sequence AND
      ((new_j->'head'->>'eventId')::bigint <= row_state.journal_event_id OR new_j->'head'->>'digest' !~ '^[0-9a-f]{64}$' OR new_j->'head'->>'digest'=repeat('00',32))) THEN
   RAISE EXCEPTION 'invalid journal head';
  END IF;
 ELSIF (new_j->>'generation')::bigint = row_state.journal_generation + 1 THEN
  IF (new_j->'head'->>'sequence')::bigint <> 0 OR (new_j->'head'->>'eventId')::bigint <> 0
   OR new_j->'head'->>'digest' <> repeat('00',32) OR new_j->'retired' IS DISTINCT FROM old_j->'head' THEN
   RAISE EXCEPTION 'invalid journal retirement';
  END IF;
 ELSE RAISE EXCEPTION 'invalid journal generation'; END IF;
 old_head := old_a->'head'; new_head := new_a->'head';
 old_prefix := old_a->'prefix'; new_prefix := new_a->'prefix';
 IF (new_a->'head'->>'sequence')::bigint < row_state.audit_head_sequence
  OR (new_a->'head'->>'eventId')::bigint < row_state.audit_head_event_id
  OR (new_a->'lastEventId')::bigint < row_state.audit_last_event_id
  OR (new_a->'lastEventId')::bigint < (new_a->'head'->>'eventId')::bigint
  OR (new_a->'prefix'->>'sequence')::bigint < row_state.audit_prefix_sequence
  OR (new_a->'prefix'->>'sequence')::bigint > (new_a->'head'->>'sequence')::bigint
  OR (new_a->'prefix'->>'eventId')::bigint > (new_a->'head'->>'eventId')::bigint
  OR ((new_a->'head'->>'sequence')::bigint = row_state.audit_head_sequence AND new_head IS DISTINCT FROM old_head)
  OR ((new_a->'head'->>'sequence')::bigint > row_state.audit_head_sequence AND (new_a->'head'->>'eventId')::bigint <= row_state.audit_head_event_id)
  OR ((new_a->'prefix'->>'sequence')::bigint = row_state.audit_prefix_sequence AND new_prefix IS DISTINCT FROM old_prefix)
  OR ((new_a->'prefix'->>'sequence')::bigint > row_state.audit_prefix_sequence AND (new_a->'prefix'->>'eventId')::bigint <= row_state.audit_prefix_event_id) THEN
  RAISE EXCEPTION 'audit checkpoint rollback';
 END IF;
 UPDATE motchi_checkpoint.state SET
  journal_generation=(new_j->>'generation')::bigint,
  journal_sequence=(new_j->'head'->>'sequence')::bigint,
  journal_event_id=(new_j->'head'->>'eventId')::bigint,
  journal_hash=decode(new_j->'head'->>'digest','hex'),
  journal_retired_sequence=(new_j->'retired'->>'sequence')::bigint,
  journal_retired_event_id=(new_j->'retired'->>'eventId')::bigint,
  journal_retired_hash=decode(new_j->'retired'->>'digest','hex'),
  audit_prefix_sequence=(new_a->'prefix'->>'sequence')::bigint,
  audit_prefix_event_id=(new_a->'prefix'->>'eventId')::bigint,
  audit_prefix_hash=decode(new_a->'prefix'->>'digest','hex'),
  audit_head_sequence=(new_a->'head'->>'sequence')::bigint,
  audit_head_event_id=(new_a->'head'->>'eventId')::bigint,
  audit_head_hash=decode(new_a->'head'->>'digest','hex'),
  audit_last_event_id=(new_a->>'lastEventId')::bigint,
  accepted_floor=(next->>'acceptedAt')::timestamptz,
  inventory_pin=next->>'inventoryPin'
 WHERE singleton;
 RETURN true;
END
$$;

REVOKE ALL ON motchi_checkpoint.state FROM PUBLIC;
REVOKE ALL ON motchi_checkpoint.state FROM motchi_checkpoint_runtime;
REVOKE ALL ON FUNCTION motchi_checkpoint.state_document() FROM PUBLIC;
REVOKE ALL ON FUNCTION motchi_checkpoint.load_state() FROM PUBLIC;
REVOKE ALL ON FUNCTION motchi_checkpoint.advance_state(jsonb,jsonb) FROM PUBLIC;
GRANT USAGE ON SCHEMA motchi_checkpoint TO motchi_checkpoint_runtime;
GRANT EXECUTE ON FUNCTION motchi_checkpoint.load_state() TO motchi_checkpoint_runtime;
GRANT EXECUTE ON FUNCTION motchi_checkpoint.advance_state(jsonb,jsonb) TO motchi_checkpoint_runtime;
