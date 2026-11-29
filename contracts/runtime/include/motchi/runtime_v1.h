/*
 * Motchi Runtime V1 -- the host <-> native runtime C contract.
 *
 * Contract steward: S00. Specification: contracts/runtime/RUNTIME_V1.md (normative).
 * Golden layout: contracts/runtime/fixtures/layout-v1.0.txt. Status table: fixtures/status-v1.0.txt.
 *
 * Rules that keep this header a contract and not an implementation:
 *   - Standard C only (<stdint.h>, <stddef.h>). Compiles as C11 and as C++20. No OS, C++, STL, JVM or
 *     service types. No exceptions cross it.
 *   - Fixed-width fields, explicit reserved padding, 64-bit targets only. Every table and data structure
 *     begins with a byte size so either side reads only the negotiated prefix.
 *   - Extension is append-only within major 1. A field is never moved, resized or reinterpreted.
 *   - Every allocation is freed by the side that made it. Spans are borrowed for the duration of a call.
 */
#ifndef MOTCHI_RUNTIME_V1_H
#define MOTCHI_RUNTIME_V1_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------------------------------ */
/* Toolchain and calling convention                                                                  */
/* ------------------------------------------------------------------------------------------------ */

#if defined(__cplusplus)
#define MOTCHI_RT_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#else
#define MOTCHI_RT_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

#if defined(_WIN32) && !defined(_WIN64)
#error "Motchi Runtime V1 is defined for 64-bit targets only"
#endif

#if defined(_WIN32)
#define MOTCHI_RT_CALL __cdecl
#else
#define MOTCHI_RT_CALL
#endif

/* Linkage of the single runtime entry point. The standalone executable links the runtime statically, so
   the default is plain external linkage. A future dynamically loaded module requires an ADR-004
   amendment (no unload while active, verified bytes bound to the load). */
#ifndef MOTCHI_RT_API
#define MOTCHI_RT_API
#endif

MOTCHI_RT_STATIC_ASSERT(sizeof(void*) == 8, "Runtime V1 requires 64-bit pointers");
MOTCHI_RT_STATIC_ASSERT(sizeof(float) == 4, "Runtime V1 requires 32-bit IEEE float");

/* ------------------------------------------------------------------------------------------------ */
/* Version                                                                                           */
/* ------------------------------------------------------------------------------------------------ */

#define MOTCHI_RT_ABI_MAJOR 1u
#define MOTCHI_RT_ABI_MINOR 0u /* highest minor defined by this header */

/* ------------------------------------------------------------------------------------------------ */
/* Status codes. Fixed integers; category = status / 100. Never renumbered.                          */
/* ------------------------------------------------------------------------------------------------ */

typedef int32_t motchi_rt_status;

#define MOTCHI_RT_STATUS_CATEGORY(s) ((int32_t)(s) / 100)

#define MOTCHI_RT_CATEGORY_SUCCESS 0
#define MOTCHI_RT_CATEGORY_NEGOTIATION 1
#define MOTCHI_RT_CATEGORY_ARGUMENT 2
#define MOTCHI_RT_CATEGORY_STATE 3
#define MOTCHI_RT_CATEGORY_RESOURCE 4
#define MOTCHI_RT_CATEGORY_INTERNAL 5

/* 0xx success */
#define MOTCHI_RT_OK 0
#define MOTCHI_RT_PENDING 1 /* accepted; completion is reported later (readiness callback, poll_stop) */
#define MOTCHI_RT_DROPPED 2 /* accepted and intentionally dropped or coalesced (stale sample, duplicate) */

/* 1xx negotiation: reported before any instance resource is allocated */
#define MOTCHI_RT_E_ABI_MAJOR_UNSUPPORTED 100
#define MOTCHI_RT_E_STRUCT_SIZE 101          /* struct_size below the V1.0 minimum or above the bound */
#define MOTCHI_RT_E_RESERVED_NONZERO 102     /* a reserved field or an undefined flag bit is set */
#define MOTCHI_RT_E_MISSING_CAPABILITY 103   /* a required capability is absent or unknown */
#define MOTCHI_RT_E_PROFILE_UNSUPPORTED 104
#define MOTCHI_RT_E_PLATFORM_UNSUPPORTED 105

/* 2xx argument */
#define MOTCHI_RT_E_NULL_ARGUMENT 200
#define MOTCHI_RT_E_INVALID_ARGUMENT 201
#define MOTCHI_RT_E_BUFFER_TOO_SMALL 202
#define MOTCHI_RT_E_INVALID_UTF8 203
#define MOTCHI_RT_E_SPAN_TOO_LONG 204
#define MOTCHI_RT_E_SURFACE_MISMATCH 205     /* surface identity differs from the approved surface */
#define MOTCHI_RT_E_SURFACE_SIZE_INCONSISTENT 206 /* framebuffer/client difference above tolerance */

/* 3xx lifecycle state */
#define MOTCHI_RT_E_WRONG_STATE 300
#define MOTCHI_RT_E_REENTRANT 301            /* nested call while a host event is being dispatched; dropped */
#define MOTCHI_RT_E_STALE_GENERATION 302     /* generation or epoch not current; event dropped */
#define MOTCHI_RT_E_STOPPING 303             /* admission closed by request_stop */
#define MOTCHI_RT_E_QUIESCENCE_TIMEOUT 304   /* stop incomplete after the deadline; instance quarantined */

/* 4xx resource */
#define MOTCHI_RT_E_OUT_OF_MEMORY 400
#define MOTCHI_RT_E_DEVICE_UNAVAILABLE 401
#define MOTCHI_RT_E_QUEUE_FULL 402
#define MOTCHI_RT_E_DEADLINE_EXCEEDED 403
#define MOTCHI_RT_E_BUSY 404                 /* a previous instance is stopping or quarantined */
#define MOTCHI_RT_E_IO 405

/* 5xx internal */
#define MOTCHI_RT_E_INTERNAL 500

/* ------------------------------------------------------------------------------------------------ */
/* Identifiers                                                                                       */
/* ------------------------------------------------------------------------------------------------ */

/* Product profiles. 0 is invalid. Game host profiles are NOT defined: they require OD-01 approval and an
   ADR amendment; values >= 0x1000 are reserved for them. */
#define MOTCHI_RT_PROFILE_STANDALONE_DEV 1u

/* Platforms. 0 is invalid. */
#define MOTCHI_RT_PLATFORM_WINDOWS_X64 1u

/* Lifecycle states (motchi_rt_stop_status.state). */
#define MOTCHI_RT_STATE_NEW 1u
#define MOTCHI_RT_STATE_INITIALIZING 2u
#define MOTCHI_RT_STATE_READY 3u
#define MOTCHI_RT_STATE_ACTIVE 4u
#define MOTCHI_RT_STATE_STOPPING 5u
#define MOTCHI_RT_STATE_STOPPED 6u
#define MOTCHI_RT_STATE_FAILED 7u
#define MOTCHI_RT_STATE_QUARANTINED 8u

/* Diagnostic stages and severities. */
#define MOTCHI_RT_STAGE_NEGOTIATE 1u
#define MOTCHI_RT_STAGE_CREATE 2u
#define MOTCHI_RT_STAGE_INITIALIZE 3u
#define MOTCHI_RT_STAGE_SURFACE 4u
#define MOTCHI_RT_STAGE_FRAME 5u
#define MOTCHI_RT_STAGE_INPUT 6u
#define MOTCHI_RT_STAGE_CAPTURE 7u
#define MOTCHI_RT_STAGE_STOP 8u
#define MOTCHI_RT_STAGE_DESTROY 9u

#define MOTCHI_RT_SEVERITY_INFO 1u
#define MOTCHI_RT_SEVERITY_WARNING 2u
#define MOTCHI_RT_SEVERITY_ERROR 3u

/* Stop reasons (request_stop). */
#define MOTCHI_RT_STOP_HOST_SHUTDOWN 1u
#define MOTCHI_RT_STOP_SURFACE_CLOSING 2u /* the host is about to destroy the target window */
#define MOTCHI_RT_STOP_FAILURE 3u

/* ------------------------------------------------------------------------------------------------ */
/* Capabilities                                                                                      */
/* ------------------------------------------------------------------------------------------------ */

/* Host capabilities (motchi_rt_host_v1.header.capabilities). */
#define MOTCHI_RT_HOST_CAP_SURFACE_EVENTS (1ull << 0)
#define MOTCHI_RT_HOST_CAP_INPUT_EVENTS (1ull << 1)
#define MOTCHI_RT_HOST_CAP_CAPTURE_CONTROL (1ull << 2) /* host applies capture intents and acks them */
#define MOTCHI_RT_HOST_CAP_FRAME_SAMPLES (1ull << 3)   /* host supplies an approved game frame counter */
#define MOTCHI_RT_HOST_CAP_DIAGNOSTIC_SINK (1ull << 4)
/* Binding lifecycle assertions (ADR-003 amendment). A host that cannot assert all three is rejected. */
#define MOTCHI_RT_HOST_CAP_NON_REENTRANT_EVENTS (1ull << 5)
#define MOTCHI_RT_HOST_CAP_STOP_BEFORE_SURFACE_DESTROY (1ull << 6)
#define MOTCHI_RT_HOST_CAP_NO_UNLOAD_WHILE_ACTIVE (1ull << 7)

#define MOTCHI_RT_HOST_CAPS_KNOWN_V1_0 0xFFull
/* Host capabilities every V1 runtime requires, whatever its table header declares. */
#define MOTCHI_RT_HOST_CAPS_REQUIRED_V1_0                                                                \
    (MOTCHI_RT_HOST_CAP_SURFACE_EVENTS | MOTCHI_RT_HOST_CAP_NON_REENTRANT_EVENTS |                         \
     MOTCHI_RT_HOST_CAP_STOP_BEFORE_SURFACE_DESTROY | MOTCHI_RT_HOST_CAP_NO_UNLOAD_WHILE_ACTIVE)

/* Runtime capabilities (motchi_rt_api_v1.header.capabilities). */
#define MOTCHI_RT_RUNTIME_CAP_OWNS_RENDERER (1ull << 0) /* runtime owns device, composition and pacing */
#define MOTCHI_RT_RUNTIME_CAP_INPUT (1ull << 1)
#define MOTCHI_RT_RUNTIME_CAP_FRAME_SAMPLES (1ull << 2)  /* consumes host frame samples (FPS Display) */
#define MOTCHI_RT_RUNTIME_CAP_CAPTURE_INTENT (1ull << 3) /* may request capture through the host */

#define MOTCHI_RT_RUNTIME_CAPS_KNOWN_V1_0 0x0Full

/* ------------------------------------------------------------------------------------------------ */
/* Bounds (V1.0)                                                                                     */
/* ------------------------------------------------------------------------------------------------ */

#define MOTCHI_RT_MAX_STRUCT_SIZE 4096u           /* upper bound accepted for any struct_size */
#define MOTCHI_RT_MAX_INPUT_BATCH 256u
#define MOTCHI_RT_MAX_DATA_ROOT_BYTES 1024u
#define MOTCHI_RT_MAX_OPTIONS_BYTES 4096u
#define MOTCHI_RT_MAX_DIAGNOSTIC_CONTEXT_BYTES 256u
#define MOTCHI_RT_MAX_SURFACE_EXTENT 16384u
#define MOTCHI_RT_SURFACE_SIZE_TOLERANCE_PX 2u    /* framebuffer vs client, per axis, per generation */
#define MOTCHI_RT_MIN_DPI 48u
#define MOTCHI_RT_MAX_DPI 960u
#define MOTCHI_RT_MAX_READINESS_TIMEOUT_MS 30000u
#define MOTCHI_RT_STOP_QUIESCENCE_TIMEOUT_MS 5000u
#define MOTCHI_RT_MAX_FRAME_INTERVAL_NS 10000000000ull
#define MOTCHI_RT_MAX_MOUSE_BUTTON 5u

/* ------------------------------------------------------------------------------------------------ */
/* Common structures                                                                                 */
/* ------------------------------------------------------------------------------------------------ */

/* Borrowed, length-bounded UTF-8. Not NUL-terminated. data may be NULL only when size is 0. Valid only
   for the duration of the call that receives it; copy to retain. U+0000 is not permitted. */
typedef struct motchi_rt_utf8 {
    const char* data;   /*  0 */
    uint32_t size;      /*  8 bytes, not code points */
    uint32_t reserved0; /* 12 must be 0 */
} motchi_rt_utf8;       /* 16 */

/* Leading header of both function tables. */
typedef struct motchi_rt_table_header {
    uint32_t struct_size;           /*  0 size of the complete table as built by its producer */
    uint16_t abi_major;             /*  4 */
    uint16_t abi_minor;             /*  6 highest minor the producer implements */
    uint64_t capabilities;          /*  8 bits this side offers */
    uint64_t required_capabilities; /* 16 bits this side requires of its peer */
    uint64_t reserved0;             /* 24 must be 0 */
} motchi_rt_table_header;           /* 32 */

/* Opaque runtime instance, owned by the runtime. Freed only by destroy. */
typedef struct motchi_rt_instance motchi_rt_instance;

/* ------------------------------------------------------------------------------------------------ */
/* Host -> runtime data                                                                              */
/* ------------------------------------------------------------------------------------------------ */

typedef struct motchi_rt_diagnostic {
    uint32_t struct_size;         /*  0 */
    uint32_t severity;            /*  4 MOTCHI_RT_SEVERITY_* */
    uint32_t stage;               /*  8 MOTCHI_RT_STAGE_* */
    motchi_rt_status code;        /* 12 stable status code */
    uint64_t instance_generation; /* 16 0 before initialize */
    motchi_rt_utf8 context;       /* 24 sanitized, <= MOTCHI_RT_MAX_DIAGNOSTIC_CONTEXT_BYTES */
} motchi_rt_diagnostic;           /* 40 */

/* Host callbacks. Each one only schedules bounded work on the host side; none may call back into the
   runtime, block on the runtime, or invoke a blocking host operation. Thread affinity is per callback
   (RUNTIME_V1.md, "Thread affinity"). */
typedef void(MOTCHI_RT_CALL* motchi_rt_diagnostic_fn)(void* context, const motchi_rt_diagnostic* event);
typedef void(MOTCHI_RT_CALL* motchi_rt_readiness_fn)(void* context, uint64_t instance_generation,
                                                     motchi_rt_status status);
typedef void(MOTCHI_RT_CALL* motchi_rt_capture_intent_fn)(void* context, uint32_t capture_epoch,
                                                          uint32_t intent);
typedef void(MOTCHI_RT_CALL* motchi_rt_stop_progress_fn)(void* context, uint64_t instance_generation);

#define MOTCHI_RT_CAPTURE_INTENT_RELEASE 0u
#define MOTCHI_RT_CAPTURE_INTENT_ACQUIRE 1u

typedef struct motchi_rt_host_v1 {
    motchi_rt_table_header header;              /*  0 */
    void* context;                              /* 32 opaque, passed back to every callback */
    motchi_rt_diagnostic_fn diagnostic;         /* 40 required iff HOST_CAP_DIAGNOSTIC_SINK */
    motchi_rt_readiness_fn readiness;           /* 48 required */
    motchi_rt_capture_intent_fn capture_intent; /* 56 required iff HOST_CAP_CAPTURE_CONTROL */
    motchi_rt_stop_progress_fn stop_progress;   /* 64 optional (NULL: host polls) */
} motchi_rt_host_v1;                            /* 72 */

typedef struct motchi_rt_query_info {
    uint32_t struct_size;          /*  0 */
    uint32_t profile_id;           /*  4 MOTCHI_RT_PROFILE_* */
    uint32_t platform_id;          /*  8 MOTCHI_RT_PLATFORM_* */
    uint32_t reserved0;            /* 12 must be 0 */
    const motchi_rt_host_v1* host; /* 16 */
} motchi_rt_query_info;            /* 24 */

/* Sized output: the caller sets struct_size to its capacity; the runtime writes at most that many bytes
   and sets struct_size to the number written. Capacity below the V1.0 size is E_BUFFER_TOO_SMALL. */
typedef struct motchi_rt_query_result {
    uint32_t struct_size;          /*  0 */
    uint16_t abi_major;            /*  4 negotiated */
    uint16_t abi_minor;            /*  6 negotiated: min(host, runtime) */
    uint64_t host_capabilities;    /*  8 host bits known at the negotiated minor */
    uint64_t runtime_capabilities; /* 16 runtime bits known at the negotiated minor */
    uint64_t reserved0;            /* 24 written as 0 */
} motchi_rt_query_result;          /* 32 */

typedef struct motchi_rt_create_info {
    uint32_t struct_size;          /*  0 */
    uint32_t profile_id;           /*  4 */
    uint32_t platform_id;          /*  8 */
    uint32_t reserved0;            /* 12 must be 0 */
    const motchi_rt_host_v1* host; /* 16 must stay valid until destroy returns */
    uint64_t surface_handle;       /* 24 approved target surface; windows-x64: top-level HWND value */
    motchi_rt_utf8 data_root;      /* 32 Motchi-owned data directory (absolute), copied */
    motchi_rt_utf8 options;        /* 48 local options, copied; never service origins or credentials */
} motchi_rt_create_info;           /* 64 */

typedef struct motchi_rt_init_info {
    uint32_t struct_size;          /*  0 */
    uint32_t readiness_timeout_ms; /*  4 1..MOTCHI_RT_MAX_READINESS_TIMEOUT_MS */
    uint64_t instance_generation;  /*  8 nonzero, assigned by the host */
} motchi_rt_init_info;             /* 16 */

#define MOTCHI_RT_SURFACE_FOCUSED (1u << 0)
#define MOTCHI_RT_SURFACE_VISIBLE (1u << 1)
#define MOTCHI_RT_SURFACE_MINIMIZED (1u << 2)
#define MOTCHI_RT_SURFACE_FLAGS_KNOWN_V1_0 0x7u

typedef struct motchi_rt_surface_info {
    uint32_t struct_size;        /*  0 */
    uint32_t flags;              /*  4 MOTCHI_RT_SURFACE_* */
    uint64_t surface_handle;     /*  8 must equal create_info.surface_handle */
    uint64_t generation;         /* 16 strictly increasing, nonzero */
    uint32_t client_width;       /* 24 physical pixels; authoritative for mapping */
    uint32_t client_height;      /* 28 */
    uint32_t framebuffer_width;  /* 32 0 with height 0: unknown */
    uint32_t framebuffer_height; /* 36 */
    uint32_t dpi_x;              /* 40 */
    uint32_t dpi_y;              /* 44 */
} motchi_rt_surface_info;        /* 48 */

#define MOTCHI_RT_INPUT_KEY 1u          /* code: scan code (set 1; 0xE0xx extended); value: 0 up 1 down 2 repeat */
#define MOTCHI_RT_INPUT_TEXT 2u         /* code: Unicode scalar value; distinct from key events */
#define MOTCHI_RT_INPUT_MOUSE_MOVE 3u   /* x, y */
#define MOTCHI_RT_INPUT_MOUSE_BUTTON 4u /* code: 1..5; value: 0 up 1 down; x, y */
#define MOTCHI_RT_INPUT_WHEEL 5u        /* code: 0 vertical 1 horizontal; value: delta, 120 per notch */
#define MOTCHI_RT_INPUT_CANCEL 6u       /* discard transient interaction (overflow resync, focus loss) */

#define MOTCHI_RT_MOD_SHIFT (1u << 0)
#define MOTCHI_RT_MOD_CTRL (1u << 1)
#define MOTCHI_RT_MOD_ALT (1u << 2)
#define MOTCHI_RT_MOD_SUPER (1u << 3)
#define MOTCHI_RT_MODS_KNOWN_V1_0 0xFu

typedef struct motchi_rt_input_event {
    uint16_t kind;          /*  0 MOTCHI_RT_INPUT_* */
    uint16_t modifiers;     /*  2 MOTCHI_RT_MOD_* */
    uint32_t code;          /*  4 */
    int32_t value;          /*  8 */
    uint32_t capture_epoch; /* 12 epoch in force when the host produced the event */
    float x;                /* 16 normalized to the client area, [0, 1] */
    float y;                /* 20 */
    uint64_t timestamp_ns;  /* 24 monotonic */
} motchi_rt_input_event;    /* 32 */

#define MOTCHI_RT_DISPOSITION_PASS 0u     /* host keeps the event (passed to the game/harness) */
#define MOTCHI_RT_DISPOSITION_CONSUMED 1u /* runtime took the event */
#define MOTCHI_RT_DISPOSITION_DROPPED 2u  /* stale epoch, overflow or stopping */

typedef struct motchi_rt_input_batch {
    uint32_t struct_size;                /*  0 */
    uint32_t event_count;                /*  4 <= MOTCHI_RT_MAX_INPUT_BATCH */
    const motchi_rt_input_event* events; /*  8 borrowed */
    uint8_t* dispositions;               /* 16 out: one MOTCHI_RT_DISPOSITION_* per event */
    uint32_t disposition_capacity;       /* 24 must be >= event_count */
    uint32_t capture_epoch;              /* 28 host's current capture epoch */
} motchi_rt_input_batch;                 /* 32 */

#define MOTCHI_RT_CAPTURE_NONE 0u    /* host owns keyboard and pointer */
#define MOTCHI_RT_CAPTURE_RUNTIME 1u /* runtime UI holds the capture lease */

#define MOTCHI_RT_CAPTURE_CURSOR_VISIBLE (1u << 0)
#define MOTCHI_RT_CAPTURE_FLAGS_KNOWN_V1_0 0x1u

typedef struct motchi_rt_capture_info {
    uint32_t struct_size;   /*  0 */
    uint32_t capture_epoch; /*  4 strictly increasing */
    uint32_t state;         /*  8 MOTCHI_RT_CAPTURE_NONE / RUNTIME, host-authoritative */
    uint32_t flags;         /* 12 MOTCHI_RT_CAPTURE_* flags */
} motchi_rt_capture_info;   /* 16 */

#define MOTCHI_RT_SAMPLE_HAS_TIMESTAMP (1u << 0)
#define MOTCHI_RT_SAMPLE_HAS_INTERVAL (1u << 1)
#define MOTCHI_RT_SAMPLE_SYNTHETIC (1u << 2) /* standalone harness sample, never a game counter */
#define MOTCHI_RT_SAMPLE_FLAGS_KNOWN_V1_0 0x7u

typedef struct motchi_rt_frame_sample {
    uint32_t struct_size;  /*  0 */
    uint32_t flags;        /*  4 MOTCHI_RT_SAMPLE_*; at least one of HAS_TIMESTAMP / HAS_INTERVAL */
    uint64_t frame_index;  /*  8 host frame counter, strictly increasing */
    uint64_t timestamp_ns; /* 16 monotonic time of the host frame */
    uint64_t interval_ns;  /* 24 duration of the previous presented host frame */
} motchi_rt_frame_sample;  /* 32 */

typedef struct motchi_rt_stop_status {
    uint32_t struct_size;    /*  0 caller capacity in, bytes written out */
    uint32_t state;          /*  4 MOTCHI_RT_STATE_* */
    motchi_rt_status result; /*  8 terminal result of the instance */
    uint32_t reserved0;      /* 12 written as 0 */
    uint64_t elapsed_ms;     /* 16 since the first request_stop */
} motchi_rt_stop_status;     /* 24 */

/* ------------------------------------------------------------------------------------------------ */
/* Runtime function table                                                                            */
/* ------------------------------------------------------------------------------------------------ */

typedef motchi_rt_status(MOTCHI_RT_CALL* motchi_rt_query_fn)(const motchi_rt_query_info* info,
                                                             motchi_rt_query_result* result);
typedef motchi_rt_status(MOTCHI_RT_CALL* motchi_rt_create_fn)(const motchi_rt_create_info* info,
                                                              motchi_rt_instance** out_instance);
typedef motchi_rt_status(MOTCHI_RT_CALL* motchi_rt_initialize_fn)(motchi_rt_instance* instance,
                                                                  const motchi_rt_init_info* info);
typedef motchi_rt_status(MOTCHI_RT_CALL* motchi_rt_surface_changed_fn)(motchi_rt_instance* instance,
                                                                       const motchi_rt_surface_info* info);
typedef motchi_rt_status(MOTCHI_RT_CALL* motchi_rt_request_frame_fn)(motchi_rt_instance* instance,
                                                                     uint64_t surface_generation);
typedef motchi_rt_status(MOTCHI_RT_CALL* motchi_rt_input_fn)(motchi_rt_instance* instance,
                                                             const motchi_rt_input_batch* batch);
typedef motchi_rt_status(MOTCHI_RT_CALL* motchi_rt_capture_changed_fn)(motchi_rt_instance* instance,
                                                                       const motchi_rt_capture_info* info);
typedef motchi_rt_status(MOTCHI_RT_CALL* motchi_rt_frame_sample_fn)(motchi_rt_instance* instance,
                                                                    const motchi_rt_frame_sample* sample);
typedef motchi_rt_status(MOTCHI_RT_CALL* motchi_rt_request_stop_fn)(motchi_rt_instance* instance,
                                                                    uint32_t reason);
typedef motchi_rt_status(MOTCHI_RT_CALL* motchi_rt_poll_stop_fn)(motchi_rt_instance* instance,
                                                                 motchi_rt_stop_status* status);
typedef motchi_rt_status(MOTCHI_RT_CALL* motchi_rt_destroy_fn)(motchi_rt_instance* instance);

typedef struct motchi_rt_api_v1 {
    motchi_rt_table_header header;               /*   0 */
    motchi_rt_query_fn query;                    /*  32 */
    motchi_rt_create_fn create;                  /*  40 */
    motchi_rt_initialize_fn initialize;          /*  48 */
    motchi_rt_surface_changed_fn surface_changed; /* 56 */
    motchi_rt_request_frame_fn request_frame;    /*  64 */
    motchi_rt_input_fn input;                    /*  72 */
    motchi_rt_capture_changed_fn capture_changed; /* 80 */
    motchi_rt_frame_sample_fn frame_sample;      /*  88 */
    motchi_rt_request_stop_fn request_stop;      /*  96 */
    motchi_rt_poll_stop_fn poll_stop;            /* 104 */
    motchi_rt_destroy_fn destroy;                /* 112 */
} motchi_rt_api_v1;                              /* 120 */

/* The single runtime entry point. Returns NULL when abi_major is not supported. Side-effect free; the
   returned table is immutable and valid for the life of the runtime image. */
#define MOTCHI_RT_ENTRY_NAME "motchi_runtime_v1_get_api"
typedef const motchi_rt_api_v1*(MOTCHI_RT_CALL* motchi_rt_get_api_fn)(uint32_t abi_major);
MOTCHI_RT_API const motchi_rt_api_v1* MOTCHI_RT_CALL motchi_runtime_v1_get_api(uint32_t abi_major);

/* ------------------------------------------------------------------------------------------------ */
/* V1.0 sizes (frozen) and self-checks                                                               */
/* ------------------------------------------------------------------------------------------------ */

#define MOTCHI_RT_UTF8_SIZE_V1_0 16u
#define MOTCHI_RT_TABLE_HEADER_SIZE_V1_0 32u
#define MOTCHI_RT_DIAGNOSTIC_SIZE_V1_0 40u
#define MOTCHI_RT_HOST_SIZE_V1_0 72u
#define MOTCHI_RT_QUERY_INFO_SIZE_V1_0 24u
#define MOTCHI_RT_QUERY_RESULT_SIZE_V1_0 32u
#define MOTCHI_RT_CREATE_INFO_SIZE_V1_0 64u
#define MOTCHI_RT_INIT_INFO_SIZE_V1_0 16u
#define MOTCHI_RT_SURFACE_INFO_SIZE_V1_0 48u
#define MOTCHI_RT_INPUT_EVENT_SIZE_V1_0 32u
#define MOTCHI_RT_INPUT_BATCH_SIZE_V1_0 32u
#define MOTCHI_RT_CAPTURE_INFO_SIZE_V1_0 16u
#define MOTCHI_RT_FRAME_SAMPLE_SIZE_V1_0 32u
#define MOTCHI_RT_STOP_STATUS_SIZE_V1_0 24u
#define MOTCHI_RT_API_SIZE_V1_0 120u

MOTCHI_RT_STATIC_ASSERT(sizeof(motchi_rt_utf8) == MOTCHI_RT_UTF8_SIZE_V1_0, "utf8 layout");
MOTCHI_RT_STATIC_ASSERT(sizeof(motchi_rt_table_header) == MOTCHI_RT_TABLE_HEADER_SIZE_V1_0, "header layout");
MOTCHI_RT_STATIC_ASSERT(sizeof(motchi_rt_diagnostic) == MOTCHI_RT_DIAGNOSTIC_SIZE_V1_0, "diagnostic layout");
MOTCHI_RT_STATIC_ASSERT(sizeof(motchi_rt_host_v1) == MOTCHI_RT_HOST_SIZE_V1_0, "host layout");
MOTCHI_RT_STATIC_ASSERT(sizeof(motchi_rt_query_info) == MOTCHI_RT_QUERY_INFO_SIZE_V1_0, "query info layout");
MOTCHI_RT_STATIC_ASSERT(sizeof(motchi_rt_query_result) == MOTCHI_RT_QUERY_RESULT_SIZE_V1_0, "query result layout");
MOTCHI_RT_STATIC_ASSERT(sizeof(motchi_rt_create_info) == MOTCHI_RT_CREATE_INFO_SIZE_V1_0, "create info layout");
MOTCHI_RT_STATIC_ASSERT(sizeof(motchi_rt_init_info) == MOTCHI_RT_INIT_INFO_SIZE_V1_0, "init info layout");
MOTCHI_RT_STATIC_ASSERT(sizeof(motchi_rt_surface_info) == MOTCHI_RT_SURFACE_INFO_SIZE_V1_0, "surface layout");
MOTCHI_RT_STATIC_ASSERT(sizeof(motchi_rt_input_event) == MOTCHI_RT_INPUT_EVENT_SIZE_V1_0, "input event layout");
MOTCHI_RT_STATIC_ASSERT(sizeof(motchi_rt_input_batch) == MOTCHI_RT_INPUT_BATCH_SIZE_V1_0, "input batch layout");
MOTCHI_RT_STATIC_ASSERT(sizeof(motchi_rt_capture_info) == MOTCHI_RT_CAPTURE_INFO_SIZE_V1_0, "capture layout");
MOTCHI_RT_STATIC_ASSERT(sizeof(motchi_rt_frame_sample) == MOTCHI_RT_FRAME_SAMPLE_SIZE_V1_0, "sample layout");
MOTCHI_RT_STATIC_ASSERT(sizeof(motchi_rt_stop_status) == MOTCHI_RT_STOP_STATUS_SIZE_V1_0, "stop status layout");
MOTCHI_RT_STATIC_ASSERT(sizeof(motchi_rt_api_v1) == MOTCHI_RT_API_SIZE_V1_0, "api layout");

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* MOTCHI_RUNTIME_V1_H */
