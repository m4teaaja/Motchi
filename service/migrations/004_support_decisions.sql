-- A verified support decision is consumed in the same transaction as the
-- legacy HWID reset and its audit event. The unique reference is the replay
-- arbiter; expired rows are removed by bounded maintenance after 90 days.
CREATE TABLE public.support_decisions (
 reference text PRIMARY KEY CHECK(reference ~ '^[0-9a-f]{32}$'),
 account_id text NOT NULL REFERENCES public.accounts(discord_id),
 generation bigint NOT NULL CHECK(generation > 0),
 expires_at timestamptz NOT NULL,
 consumed_at timestamptz NOT NULL DEFAULT statement_timestamp()
);
CREATE INDEX support_decisions_expiry ON public.support_decisions(expires_at, reference);
