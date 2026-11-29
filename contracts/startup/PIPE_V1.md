# Startup pipe binding V1 (standalone development/QA)

**Version** · 1.0, frozen by S00 on 2026-11-29. **Scope** · Binds the [transport-neutral startup contract](STARTUP_V1.md) to a framed byte stream between the standalone shell (controller) and the short-lived Go helper (provider) over explicitly inherited anonymous pipes. It is a development/QA adapter only and does not establish a production transport, process or installation. **C constants** · [`include/motchi/startup_pipe_v1.h`](include/motchi/startup_pipe_v1.h). **Golden corpus** · [`fixtures/pipe-v1/`](fixtures/pipe-v1/). **Consumers** · S06 (provider) and S08 (controller) implement production codecs that must reproduce the corpus. The reference codecs in `tests/contract/startup/` are test-only.

## Frame header

All integers are little-endian. A frame is exactly 24 header bytes plus `payload_length` payload bytes.

| Offset | Size | Field | Rule |
| --- | --- | --- | --- |
| 0 | 4 | `magic` | `4D 54 53 50` ("MTSP") |
| 4 | 1 | `major` | 1. Any other value is `unsupported_major` and terminates the connection without reading further. |
| 5 | 1 | `minor` | HELLO carries the sender's highest minor. Every later frame carries the negotiated minor. |
| 6 | 2 | `type` | See frame types. |
| 8 | 2 | `flags` | 0 in V1.0 |
| 10 | 2 | `reserved` | 0 |
| 12 | 4 | `sequence` | Per direction, 1 for the first frame and +1 for every frame. |
| 16 | 4 | `generation` | 0 for HELLO, HELLO_ACK and SHUTDOWN. At least 1 otherwise. |
| 20 | 4 | `payload_length` | At most 1,091 (`MOTCHI_SP_MAX_PAYLOAD`) and at most the type maximum. |

The largest frame is 1,115 bytes (`MOTCHI_SP_MAX_FRAME`). A receiver reads the 24-byte header, validates it, and only then reads exactly `payload_length` bytes into a buffer of at most 1,091 bytes. It never allocates from an unvalidated length.

## Frame types and payloads

| Type | Name | Direction | Payload (exact layout) | Length |
| --- | --- | --- | --- | --- |
| `0x0001` | HELLO | C → P | `u32 capabilities` (0 in V1.0, unknown bits ignored) | 4 |
| `0x0002` | SIGN_IN | C → P | `u8 username_len` (1–64), username (`[a-z0-9][a-z0-9._-]{0,63}`), `u16 password_len` (1–1,024), password (strict UTF-8) | 5–1,091, exactly `3 + username_len + password_len` |
| `0x0003` | SELECT_BUILD | C → P | `u8 channel` (1–3), `u8[3]` zero | 4 |
| `0x0004` | CANCEL | C → P | none; cancels the header generation | 0 |
| `0x0005` | LAUNCH_OUTCOME | C → P | `u8 outcome` (1 started, 2 failed, 3 abandoned), `u8[3]` zero | 4 |
| `0x0006` | SHUTDOWN | C → P | none | 0 |
| `0x8001` | HELLO_ACK | P → C | `u8 selected_minor`, `u8[3]` zero, `u32 capabilities` | 8 |
| `0x8002` | STATE | P → C | `u8 state` (4, 5 or 6 only), `u8[3]` zero | 4 |
| `0x8003` | ENTITLEMENTS | P → C | `u8 count` (0–3), then `count` distinct ascending channel bytes (1–3) | exactly `1 + count` |
| `0x8004` | PROGRESS | P → C | `u8 stage` (4, 5 or 6), `u8[7]` zero, `u64 done`, `u64 total` (0 = unknown, else done ≤ total) | 24 |
| `0x8005` | ERROR | P → C | `u16 code` (startup error table), `u8 retryable` (must equal the table), `u8 stage` (2, 4, 5, 6 or 9), `u8[4]` zero, `u8[16] correlation_id` | 24 |
| `0x8006` | ARTIFACT_READY | P → C | `u32 profile_id` (1), `u8 channel` (1–3), `u8[3]` zero, `u64 artifact_size` (1–134,217,728), `u8[32] sha256` (not all zero), `u8[16] nonce` (not all zero), `u32 valid_for_ms` (1–60,000), `u8[4]` zero | 72 |
| `0x8007` | CANCELLED | P → C | none | 0 |

## Stateless frame validation

A decoder checks a frame in this order and reports the first failure by its stable name. The order is normative because the golden corpus pins it.

1. Fewer than 24 bytes available → `truncated_header`.
2. Magic → `bad_magic`. 3. Major → `unsupported_major`. 4. Flags or reserved → `reserved_nonzero`. 5. Sequence 0 → `bad_sequence`.
6. `payload_length` above 1,091 → `payload_too_large` (checked before the type, so an unknown type can never request a large read).
7. Unknown type → `unknown_type`. 8. Type from the other direction → `wrong_direction`.
9. Generation rule for the type → `bad_generation`.
10. `payload_length` above the type maximum → `payload_too_large`. Fixed-size type with any other length, or a variable type below its minimum → `bad_length`.
11. Fewer payload bytes than declared → `truncated_payload`. 12. Bytes after the frame in a single-frame vector → `trailing_bytes`.
13. Payload fields: inner lengths inconsistent with `payload_length` → `bad_length`; non-zero reserved payload bytes → `reserved_nonzero`; any other field rule → `invalid_field`.

## Session rules (controller receiving from provider)

These rules are pinned by the session scenarios in [`fixtures/pipe-v1/sessions/`](fixtures/pipe-v1/sessions/). Any violation is terminal for the connection: the controller stops reading, fails the current generation with `protocol_violation`, never launches and closes both pipes. Late frames are dropped and counted, not errors.

| Rule | Outcome |
| --- | --- |
| The first provider frame must be HELLO_ACK with `selected_minor` ≤ the offered minor and header minor equal to it. | `handshake_required` / `unexpected_minor` |
| After the handshake every frame carries the negotiated minor. | `unexpected_minor` |
| Sequence increments by exactly 1. Gaps, repeats and reordering are rejected. | `bad_sequence` |
| A generation the controller has not started, or generation 0 after the handshake. | `bad_generation` |
| A frame type that does not belong to the operation (ENTITLEMENTS for a provisioning generation, STATE/PROGRESS/ARTIFACT_READY for an authentication generation, a second HELLO_ACK). | `unexpected_type` |
| STATE must announce 4, then 5, then 6, each once. ARTIFACT_READY is valid only after STATE 6. | `invalid_transition` |
| PROGRESS stage equals the last announced state; done never decreases; total never changes once non-zero; done ≤ total. | `invalid_progress` |
| ARTIFACT_READY channel equals the selected channel. | `channel_mismatch` |
| A second ARTIFACT_READY for a generation that already produced one. Never a second launch. | `duplicate_ready` |
| More than 1,024 frames for one generation. | `flood` |
| Any frame for an older generation, or for the current generation after it completed or after the controller sent CANCEL (including an ARTIFACT_READY, which is never launched). | dropped as late |
| ENTITLEMENTS or ARTIFACT_READY completes its generation successfully. ERROR or CANCELLED completes it as failed or cancelled. | accepted |
| End of stream at a frame boundary while a generation is in progress. | `provider_lost` |
| End of stream inside a frame. | `truncated` |
| End of stream with no generation in progress. | clean |

The receive queue holds at most 16 unprocessed frames (`MOTCHI_SP_MAX_QUEUED_FRAMES`). PROGRESS frames may be coalesced to the latest value while queued. A full queue of non-coalescible frames is `flood`.

## Provider receive rules

The provider applies the same stateless validation to controller frames, plus: the first frame must be HELLO; SIGN_IN and SELECT_BUILD generations strictly increase; SELECT_BUILD is valid only with a live session and a channel from the last entitlements; CANCEL names the current generation or is ignored as late; LAUNCH_OUTCOME follows exactly one ARTIFACT_READY of that generation; SHUTDOWN ends the connection after cleanup. A violation terminates the connection after revoking and clearing session state. These rules are specified here and qualified by S06 (PRV-01); the S00 corpus pins the controller side.

## Security rules

- The password bytes in a SIGN_IN frame are wiped from every buffer on both sides immediately after encoding or decoding. Frames are never logged. Diagnostics may record type, generation, sequence, length and error names only.
- The pipes are inherited explicitly by the shell's child and carry no credentials in argv, environment, files or named endpoints.
- The handoff carries no path. The controller computes the staged location from its own fixed root and the digest and re-verifies the bytes before execution (ADR-004).

## Versioning and mixed versions

HELLO announces the controller's highest minor; HELLO_ACK selects `min(controller, provider)`. Only types and layouts defined at the negotiated minor may be sent. A V1.0 receiver accepts a HELLO from a newer minor and answers with minor 0. A frame with a different major is fatal before any further read. New minors append frame types or append payload fields to a type only when the negotiated minor includes them, and update the corpus.
