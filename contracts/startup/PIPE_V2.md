# Startup pipe binding V2

**Version** · 2.0. This binding of [Startup V2](STARTUP_V2.md) uses private inherited pipes between the independently authenticated shell and helper in owned standalone QA. [Layout table](pipe-v2.json) · [C constants](include/motchi/startup_pipe_v2.h) · [Golden vectors](fixtures/pipe-v2/README.md)

All integers are little-endian. The 24-byte header has magic `MTSP`, major at offset 4, minor at 5, u16 type at 6, zero u16 flags and reserved at 8 and 10, u32 sequence at 12, u32 generation at 16 and u32 payload length at 20. Read exactly the header first, then reject a major other than 2 before reading or buffering payload, map to 102, close, and never reconnect using V1. V2.0 requires minor 0 on every frame. Capabilities and the selected minor are zero. Frame bounds are 96 payload bytes and 120 total bytes.

| Type | Direction | Name | Exact payload |
| --- | --- | --- | --- |
| 0x0001 | C→P | HELLO | u32 zero |
| 0x0003 | C→P | SELECT_BUILD | u8 channel, 3 zero bytes |
| 0x0004 | C→P | CANCEL | empty |
| 0x0005 | C→P | LAUNCH_OUTCOME | u8 outcome (1 started, 2 failed, 3 abandoned), 3 zero bytes |
| 0x0006 | C→P | SHUTDOWN | empty |
| 0x0007 | C→P | DEVICE_AUTH | u8 mode (1 interactive, 2 remembered), u8 remember (0 or 1, must be 0 for mode 2), 2 zero bytes |
| 0x0008 | C→P | CONSUME_READY | 16-byte nonce |
| 0x8001 | P→C | HELLO_ACK | u8 selected minor, 3 zero bytes, u32 zero capabilities |
| 0x8002 | P→C | STATE | u8 stage (4–6), 3 zero bytes |
| 0x8004 | P→C | PROGRESS | u8 stage (4–6), 7 zero bytes, u64 done, u64 total (0 unknown, else done ≤ total) |
| 0x8005 | P→C | ERROR | u16 code, u8 retryable (matches table), u8 stage (2, 4, 5, 6, 9, 11 or 12), 4 zero bytes, 16-byte correlation ID (zero when absent) |
| 0x8006 | P→C | ARTIFACT_READY | 96 bytes, see offer layout |
| 0x8007 | P→C | CANCELLED | empty |
| 0x8008 | P→C | DEVICE_ENTITLEMENTS | u8 result mode (1 existing device session, 2 browser flow completed), u8 count, exactly count channel bytes (0–3 channels, strictly ascending IDs 1–3) |
| 0x8009 | P→C | READY_CONSUMED | 16-byte nonce echoed after spend and custody confirmation |

Offer layout at payload-relative offsets: u32 profile (1) at 0, u8 channel (1–3) at 4, 3 zero bytes at 5, u64 size (1–134,217,728) at 8, 32-byte SHA-256 at 16, 16-byte nonce at 48, u32 TTL (1–60,000 ms) at 64, 4 zero bytes at 68, u64 earliest signed Unix epoch milliseconds at 72 (1–253402300799999), u64 signed monotonic deadline at 80 and u64 publication anchor at 88. Use a paired, shared Windows monotonic timebase in integral boot-relative milliseconds, qualified before auth. Signed deadline must exceed anchor, anchor cannot be in the future relative to receiver time, and checked anchor + TTL must fit u64. Digest and nonces must be nonzero.

## Validation and ordering

Validation order is full header, magic, major, minor, reserved, nonzero sequence, global payload cap, known type, direction, generation class, type length, exact payload read, then reserved and semantic payload fields. Single-frame vectors additionally reject trailing bytes. Enforce per-direction sequence from 1 without wrap. HELLO, HELLO_ACK and SHUTDOWN alone have generation 0. The connection starts with HELLO then HELLO_ACK. Close on framing, ordering or future-generation violations and fence launch. Use 102 for version mismatch and 101 for other pipe faults unless Startup V2 specifies a typed local failure. EOF in an active operation is failure. Allow a maximum of 1,024 combined frames per generation and 16 queued frames at each endpoint. Coalesce progress only and fault on overflow.

The provider advances STATE 4, 5, 6 exactly once in order. PROGRESS is stage-local and monotonic, with total fixed once known. Only DEVICE_ENTITLEMENTS of the expected mode completes successful authentication. DEVICE_AUTH and SELECT_BUILD allocate strictly increasing generations with no overlap. Provisioning remains active after ARTIFACT_READY. A second offer, premature consume/ACK, wrong nonce, nonce reuse, or duplicate consume/consume ACK while active faults the connection. Accept consume after the single bound offer and its ACK while awaiting it. LAUNCH_OUTCOME is single-use after READY_CONSUMED for the same generation and connection. A started outcome follows locally correlated Runtime V1 readiness. Both endpoints apply Startup V2 cancellation and custody rules. After validating frame and sequence, ignore valid stale frames before operation-specific rules. An unsolicited matching CANCELLED outside cancellation faults unless the generation is settled. Keep frames and payloads out of logs.
