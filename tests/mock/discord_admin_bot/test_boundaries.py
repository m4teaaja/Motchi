"""Test-only boundary model; this does not model a production bot or API."""

from __future__ import annotations

import unittest
from dataclasses import dataclass


@dataclass
class Interaction:
    in_approved_guild: bool = True
    is_dm: bool = False
    cached_roles: frozenset[str] = frozenset()
    ephemeral: bool = False
    reply: str = ""


@dataclass
class FakeBackend:
    decisions: list[bool]
    audit_available: bool = True
    checks: int = 0
    mutations: int = 0

    def authorize(self) -> bool:
        self.checks += 1
        if not self.decisions:
            return False
        return self.decisions.pop(0)


@dataclass(frozen=True)
class SensitiveFixture:
    """Synthetic values for the test only; not a product data model."""

    raw_hwid: str
    token: str
    support_transcript: str
    outcome: str


@dataclass
class FakeLogger:
    entries: list[str]

    def operation_result(self, record: SensitiveFixture) -> None:
        # This test-local projection selects only the generic outcome field.
        self.entries.append(f"Protected operation {record.outcome}.")


def private_projection(record: SensitiveFixture) -> str:
    """Select a generic outcome from a test-only sensitive record."""
    return f"Protected operation {record.outcome}."


def protected_operation(
    interaction: Interaction,
    backend: FakeBackend,
    *,
    mutate: bool = False,
) -> str:
    """Apply only the agreed guards; intentionally carries no API payload."""
    if not interaction.in_approved_guild or interaction.is_dm:
        interaction.reply = "Denied."
        return "denied-context"

    interaction.ephemeral = True
    if not backend.authorize():
        interaction.reply = "Denied."
        return "denied-backend"

    if mutate and not backend.audit_available:
        interaction.reply = "Unavailable."
        return "denied-audit"

    if mutate:
        backend.mutations += 1
    interaction.reply = "Completed."
    return "completed"


class BoundaryTests(unittest.TestCase):
    def test_wrong_guild_and_dm_are_denied(self) -> None:
        for interaction in (
            Interaction(in_approved_guild=False),
            Interaction(is_dm=True),
        ):
            backend = FakeBackend([True])
            self.assertEqual(protected_operation(interaction, backend), "denied-context")
            self.assertEqual(backend.checks, 0)
            self.assertEqual(backend.mutations, 0)

    def test_protected_reply_is_private(self) -> None:
        interaction = Interaction()
        result = protected_operation(interaction, FakeBackend([True]))
        self.assertEqual(result, "completed")
        self.assertTrue(interaction.ephemeral)

    def test_backend_is_consulted_for_every_protected_operation(self) -> None:
        backend = FakeBackend([True, False])
        first = Interaction(cached_roles=frozenset({"Admin"}))
        second = Interaction(cached_roles=frozenset({"Admin"}))
        self.assertEqual(protected_operation(first, backend), "completed")
        self.assertEqual(protected_operation(second, backend), "denied-backend")
        self.assertEqual(backend.checks, 2)

    def test_bot_local_role_alone_never_authorizes(self) -> None:
        interaction = Interaction(cached_roles=frozenset({"Admin"}))
        backend = FakeBackend([False])
        self.assertEqual(protected_operation(interaction, backend), "denied-backend")
        self.assertTrue(interaction.ephemeral)
        self.assertEqual(backend.mutations, 0)

    def test_denial_and_audit_unavailability_cause_no_mutation(self) -> None:
        cases = (
            (FakeBackend([False]), "denied-backend"),  # denied / stale role
            (FakeBackend([True], audit_available=False), "denied-audit"),
        )
        for backend, expected in cases:
            with self.subTest(expected=expected):
                result = protected_operation(Interaction(), backend, mutate=True)
                self.assertEqual(result, expected)
                self.assertEqual(backend.mutations, 0)

    def test_mock_projection_and_log_omit_sensitive_sentinels(self) -> None:
        sensitive = SensitiveFixture(
            raw_hwid="HWID-SENTINEL",
            token="TOKEN-SENTINEL",
            support_transcript="TRANSCRIPT-SENTINEL",
            outcome="completed",
        )
        interaction = Interaction(ephemeral=True)
        logger = FakeLogger(entries=[])

        interaction.reply = private_projection(sensitive)
        logger.operation_result(sensitive)

        self.assertTrue(interaction.ephemeral)
        self.assertEqual(interaction.reply, "Protected operation completed.")
        self.assertEqual(logger.entries, ["Protected operation completed."])
        sentinels = (
            sensitive.raw_hwid,
            sensitive.token,
            sensitive.support_transcript,
        )
        for text in (interaction.reply, *logger.entries):
            for sentinel in sentinels:
                self.assertNotIn(sentinel, text)


if __name__ == "__main__":
    unittest.main()
