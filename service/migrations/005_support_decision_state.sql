-- Version 004 deleted decisions on success. Its surviving rows were staged
-- decisions, even though the old column default populated a timestamp.
ALTER TABLE public.support_decisions ALTER COLUMN consumed_at DROP DEFAULT, ALTER COLUMN consumed_at DROP NOT NULL;
UPDATE public.support_decisions SET consumed_at=NULL;
DROP INDEX public.support_decisions_expiry;
CREATE INDEX support_decisions_expiry ON public.support_decisions(expires_at, reference) WHERE consumed_at IS NULL;
