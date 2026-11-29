/*
 * Motchi startup contract V1 -- standalone development/QA pipe binding (framing constants).
 *
 * Normative specification: contracts/startup/PIPE_V1.md. Golden frames and the malformed corpus:
 * contracts/startup/fixtures/pipe-v1/. Data only: this header defines byte layout, not I/O. The binding is
 * a development/QA adapter; it is not a production transport and freezes no production process design.
 *
 * All integers are little-endian. A frame is a 24-byte header followed by payload_length bytes.
 */
#ifndef MOTCHI_STARTUP_PIPE_V1_H
#define MOTCHI_STARTUP_PIPE_V1_H

#include "motchi/startup_v1.h"

#define MOTCHI_SP_MAJOR 1
#define MOTCHI_SP_MINOR 0 /* highest minor defined by this header */

/* Header layout. */
#define MOTCHI_SP_MAGIC_0 0x4D /* 'M' */
#define MOTCHI_SP_MAGIC_1 0x54 /* 'T' */
#define MOTCHI_SP_MAGIC_2 0x53 /* 'S' */
#define MOTCHI_SP_MAGIC_3 0x50 /* 'P' */
#define MOTCHI_SP_OFFSET_MAGIC 0
#define MOTCHI_SP_OFFSET_MAJOR 4
#define MOTCHI_SP_OFFSET_MINOR 5
#define MOTCHI_SP_OFFSET_TYPE 6
#define MOTCHI_SP_OFFSET_FLAGS 8
#define MOTCHI_SP_OFFSET_RESERVED 10
#define MOTCHI_SP_OFFSET_SEQUENCE 12
#define MOTCHI_SP_OFFSET_GENERATION 16
#define MOTCHI_SP_OFFSET_PAYLOAD_LENGTH 20
#define MOTCHI_SP_HEADER_SIZE 24

/* Frame types: controller (shell) -> provider (helper) use 0x00xx, provider -> controller use 0x80xx. */
#define MOTCHI_SP_HELLO 0x0001
#define MOTCHI_SP_SIGN_IN 0x0002
#define MOTCHI_SP_SELECT_BUILD 0x0003
#define MOTCHI_SP_CANCEL 0x0004
#define MOTCHI_SP_LAUNCH_OUTCOME 0x0005
#define MOTCHI_SP_SHUTDOWN 0x0006
#define MOTCHI_SP_HELLO_ACK 0x8001
#define MOTCHI_SP_STATE 0x8002
#define MOTCHI_SP_ENTITLEMENTS 0x8003
#define MOTCHI_SP_PROGRESS 0x8004
#define MOTCHI_SP_ERROR 0x8005
#define MOTCHI_SP_ARTIFACT_READY 0x8006
#define MOTCHI_SP_CANCELLED 0x8007

/* Exact maximum payload lengths per type (V1.0). Fixed-size types must match exactly. */
#define MOTCHI_SP_PAYLOAD_HELLO 4
#define MOTCHI_SP_PAYLOAD_SIGN_IN_MIN 5
#define MOTCHI_SP_PAYLOAD_SIGN_IN_MAX 1091 /* 1 + 64 + 2 + 1024 */
#define MOTCHI_SP_PAYLOAD_SELECT_BUILD 4
#define MOTCHI_SP_PAYLOAD_CANCEL 0
#define MOTCHI_SP_PAYLOAD_LAUNCH_OUTCOME 4
#define MOTCHI_SP_PAYLOAD_SHUTDOWN 0
#define MOTCHI_SP_PAYLOAD_HELLO_ACK 8
#define MOTCHI_SP_PAYLOAD_STATE 4
#define MOTCHI_SP_PAYLOAD_ENTITLEMENTS_MIN 1
#define MOTCHI_SP_PAYLOAD_ENTITLEMENTS_MAX 4
#define MOTCHI_SP_PAYLOAD_PROGRESS 24
#define MOTCHI_SP_PAYLOAD_ERROR 24
#define MOTCHI_SP_PAYLOAD_ARTIFACT_READY 72
#define MOTCHI_SP_PAYLOAD_CANCELLED 0

#define MOTCHI_SP_MAX_PAYLOAD 1091
#define MOTCHI_SP_MAX_FRAME 1115 /* MOTCHI_SP_HEADER_SIZE + MOTCHI_SP_MAX_PAYLOAD */

/* Flood and queue bounds. */
#define MOTCHI_SP_MAX_FRAMES_PER_GENERATION 1024
#define MOTCHI_SP_MAX_QUEUED_FRAMES 16

/* LAUNCH_OUTCOME values. */
#define MOTCHI_SP_OUTCOME_STARTED 1
#define MOTCHI_SP_OUTCOME_FAILED 2
#define MOTCHI_SP_OUTCOME_ABANDONED 3

#endif /* MOTCHI_STARTUP_PIPE_V1_H */
