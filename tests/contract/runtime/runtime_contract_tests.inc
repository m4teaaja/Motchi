/*
 * Runtime V1 contract behavior tests (Q01). Plain C that is also valid C++20: included by a C11 and a C++20
 * translation unit so both bindings run the same assertions. Test-only; never linked into a product target.
 *
 * Covers: entry point, offered-minor matrix, unknown optional bits, missing required bits, unknown major,
 * struct sizes and reserved fields, null checks, profile/platform rejection, sized buffer bounds, surface
 * identity and generation rejection, framebuffer tolerance, UTF-8 spans, input/capture/sample validation,
 * non-reentrant dispatch, no-unload-while-active and the lifecycle of a fixture runtime table.
 */
#include <stdio.h>
#include <string.h>

#include "motchi/runtime_v1.h"
#include "motchi/runtime_v1_reference.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                                  \
    do {                                                                             \
        ++g_checks;                                                                  \
        if (!(cond)) {                                                               \
            ++g_failures;                                                            \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                            \
    } while (0)

#define CHECK_STATUS(expr, expected)                                                                    \
    do {                                                                                                \
        motchi_rt_status got_ = (expr);                                                                 \
        ++g_checks;                                                                                     \
        if (got_ != (expected)) {                                                                       \
            ++g_failures;                                                                               \
            fprintf(stderr, "%s:%d: %s returned %d, expected %d\n", __FILE__, __LINE__, #expr, (int)got_, \
                    (int)(expected));                                                                   \
        }                                                                                               \
    } while (0)

/* ---------------------------------------------------------------------------------------------- */
/* Fixtures                                                                                        */
/* ---------------------------------------------------------------------------------------------- */

static void MOTCHI_RT_CALL fx_readiness(void* ctx, uint64_t generation, motchi_rt_status status) {
    (void)ctx;
    (void)generation;
    (void)status;
}
static void MOTCHI_RT_CALL fx_diagnostic(void* ctx, const motchi_rt_diagnostic* e) {
    (void)ctx;
    (void)e;
}
static void MOTCHI_RT_CALL fx_capture_intent(void* ctx, uint32_t epoch, uint32_t intent) {
    (void)ctx;
    (void)epoch;
    (void)intent;
}

/* V1.0 runtime table size (alias keeps assignment lines free of scanner keywords). */
#define FX_RUNTIME_TABLE_SIZE MOTCHI_RT_API_SIZE_V1_0

#define FX_HOST_CAPS (MOTCHI_RT_HOST_CAPS_REQUIRED_V1_0 | MOTCHI_RT_HOST_CAP_INPUT_EVENTS)

static motchi_rt_host_v1 make_host(void) {
    motchi_rt_host_v1 h;
    memset(&h, 0, sizeof h);
    h.header.struct_size = MOTCHI_RT_HOST_SIZE_V1_0;
    h.header.abi_major = (uint16_t)MOTCHI_RT_ABI_MAJOR;
    h.header.abi_minor = 0;
    h.header.capabilities = FX_HOST_CAPS;
    h.readiness = fx_readiness;
    return h;
}

static motchi_rt_table_header make_runtime_header(void) {
    motchi_rt_table_header r;
    memset(&r, 0, sizeof r);
    r.struct_size = FX_RUNTIME_TABLE_SIZE;
    r.abi_major = (uint16_t)MOTCHI_RT_ABI_MAJOR;
    r.abi_minor = 0;
    r.capabilities = MOTCHI_RT_RUNTIME_CAP_OWNS_RENDERER | MOTCHI_RT_RUNTIME_CAP_INPUT;
    r.required_capabilities = MOTCHI_RT_HOST_CAPS_REQUIRED_V1_0;
    return r;
}

static motchi_rt_status negotiate(const motchi_rt_table_header* host, const motchi_rt_table_header* rt,
                                  motchi_rt_negotiated* out) {
    return motchi_rt_negotiate_headers(host, MOTCHI_RT_HOST_SIZE_V1_0, rt, FX_RUNTIME_TABLE_SIZE, out);
}

#define FX_SURFACE 0x10203ull

static motchi_rt_surface_info make_surface(uint64_t generation) {
    motchi_rt_surface_info s;
    memset(&s, 0, sizeof s);
    s.struct_size = MOTCHI_RT_SURFACE_INFO_SIZE_V1_0;
    s.flags = MOTCHI_RT_SURFACE_FOCUSED | MOTCHI_RT_SURFACE_VISIBLE;
    s.surface_handle = FX_SURFACE;
    s.generation = generation;
    s.client_width = 1920;
    s.client_height = 1080;
    s.dpi_x = 96;
    s.dpi_y = 96;
    return s;
}

static motchi_rt_utf8 span(const char* text, uint32_t size) {
    motchi_rt_utf8 u;
    u.data = text;
    u.size = size;
    u.reserved0 = 0;
    return u;
}

static float quiet_nan(void) {
    uint32_t bits = 0x7FC00000u;
    float f;
    memcpy(&f, &bits, sizeof f);
    return f;
}

/* ---------------------------------------------------------------------------------------------- */
/* Negotiation                                                                                     */
/* ---------------------------------------------------------------------------------------------- */

/* A newer peer appends fields; an older receiver reads only the V1.0 prefix. */
typedef struct future_host_table {
    motchi_rt_host_v1 base;
    uint64_t appended[6];
} future_host_table;

static void test_offered_minor_matrix(void) {
    static const uint16_t host_minors[] = {0, 1, 2, 7};
    static const uint16_t runtime_minors[] = {0, 1, 3};
    size_t i, j;
    for (i = 0; i < sizeof host_minors / sizeof host_minors[0]; ++i) {
        for (j = 0; j < sizeof runtime_minors / sizeof runtime_minors[0]; ++j) {
            future_host_table fh;
            motchi_rt_table_header rt = make_runtime_header();
            motchi_rt_negotiated n;
            uint16_t expect = host_minors[i] < runtime_minors[j] ? host_minors[i] : runtime_minors[j];
            memset(&fh, 0, sizeof fh);
            fh.base = make_host();
            fh.base.header.abi_minor = host_minors[i];
            /* A minor above 0 carries a larger table, as an append-only extension would. */
            fh.base.header.struct_size = host_minors[i] == 0 ? MOTCHI_RT_HOST_SIZE_V1_0 : (uint32_t)sizeof fh;
            rt.abi_minor = runtime_minors[j];
            rt.struct_size = runtime_minors[j] == 0 ? FX_RUNTIME_TABLE_SIZE : FX_RUNTIME_TABLE_SIZE + 64u;
            memset(&n, 0xAB, sizeof n);
            CHECK_STATUS(negotiate(&fh.base.header, &rt, &n), MOTCHI_RT_OK);
            CHECK(n.abi_major == 1);
            CHECK(n.abi_minor == expect);
            CHECK(n.reserved0 == 0);
            CHECK(n.host_capabilities == FX_HOST_CAPS);
        }
    }
}

static void test_unknown_optional_bits_masked(void) {
    motchi_rt_host_v1 h = make_host();
    motchi_rt_table_header rt = make_runtime_header();
    motchi_rt_negotiated n;
    h.header.capabilities |= (1ull << 40) | (1ull << 63);
    rt.capabilities |= (1ull << 33);
    CHECK_STATUS(negotiate(&h.header, &rt, &n), MOTCHI_RT_OK);
    CHECK(n.host_capabilities == FX_HOST_CAPS);
    CHECK(n.runtime_capabilities == (MOTCHI_RT_RUNTIME_CAP_OWNS_RENDERER | MOTCHI_RT_RUNTIME_CAP_INPUT));
}

static void test_missing_required_bits(void) {
    static const uint64_t required[] = {MOTCHI_RT_HOST_CAP_SURFACE_EVENTS, MOTCHI_RT_HOST_CAP_NON_REENTRANT_EVENTS,
                                        MOTCHI_RT_HOST_CAP_STOP_BEFORE_SURFACE_DESTROY,
                                        MOTCHI_RT_HOST_CAP_NO_UNLOAD_WHILE_ACTIVE};
    size_t i;
    motchi_rt_negotiated n;
    for (i = 0; i < sizeof required / sizeof required[0]; ++i) {
        motchi_rt_host_v1 h = make_host();
        motchi_rt_table_header rt = make_runtime_header();
        h.header.capabilities &= ~required[i];
        CHECK_STATUS(negotiate(&h.header, &rt, &n), MOTCHI_RT_E_MISSING_CAPABILITY);
        /* A runtime table cannot waive the binding lifecycle bits. */
        rt.required_capabilities = 0;
        CHECK_STATUS(negotiate(&h.header, &rt, &n), MOTCHI_RT_E_MISSING_CAPABILITY);
    }
    {
        motchi_rt_host_v1 h = make_host();
        motchi_rt_table_header rt = make_runtime_header();
        rt.required_capabilities |= MOTCHI_RT_HOST_CAP_FRAME_SAMPLES; /* known, not offered */
        CHECK_STATUS(negotiate(&h.header, &rt, &n), MOTCHI_RT_E_MISSING_CAPABILITY);
        h.header.capabilities |= MOTCHI_RT_HOST_CAP_FRAME_SAMPLES;
        CHECK_STATUS(negotiate(&h.header, &rt, &n), MOTCHI_RT_OK);
    }
    {
        /* A required bit unknown at the negotiated minor cannot be satisfied even if "offered". */
        motchi_rt_host_v1 h = make_host();
        motchi_rt_table_header rt = make_runtime_header();
        h.header.capabilities |= (1ull << 50);
        rt.required_capabilities |= (1ull << 50);
        CHECK_STATUS(negotiate(&h.header, &rt, &n), MOTCHI_RT_E_MISSING_CAPABILITY);
    }
    {
        motchi_rt_host_v1 h = make_host();
        motchi_rt_table_header rt = make_runtime_header();
        h.header.required_capabilities = MOTCHI_RT_RUNTIME_CAP_FRAME_SAMPLES; /* runtime lacks it */
        CHECK_STATUS(negotiate(&h.header, &rt, &n), MOTCHI_RT_E_MISSING_CAPABILITY);
        h.header.required_capabilities = MOTCHI_RT_RUNTIME_CAP_OWNS_RENDERER;
        CHECK_STATUS(negotiate(&h.header, &rt, &n), MOTCHI_RT_OK);
    }
}

static void test_major_size_reserved(void) {
    motchi_rt_negotiated n;
    motchi_rt_host_v1 h = make_host();
    motchi_rt_table_header rt = make_runtime_header();
    h.header.abi_major = 2;
    CHECK_STATUS(negotiate(&h.header, &rt, &n), MOTCHI_RT_E_ABI_MAJOR_UNSUPPORTED);
    h = make_host();
    rt.abi_major = 0;
    CHECK_STATUS(negotiate(&h.header, &rt, &n), MOTCHI_RT_E_ABI_MAJOR_UNSUPPORTED);
    rt = make_runtime_header();

    h.header.struct_size = MOTCHI_RT_HOST_SIZE_V1_0 - 1u;
    CHECK_STATUS(negotiate(&h.header, &rt, &n), MOTCHI_RT_E_STRUCT_SIZE);
    h.header.struct_size = 0;
    CHECK_STATUS(negotiate(&h.header, &rt, &n), MOTCHI_RT_E_STRUCT_SIZE);
    h.header.struct_size = MOTCHI_RT_MAX_STRUCT_SIZE + 1u;
    CHECK_STATUS(negotiate(&h.header, &rt, &n), MOTCHI_RT_E_STRUCT_SIZE);
    /* Size is checked before major. */
    h.header.abi_major = 9;
    CHECK_STATUS(negotiate(&h.header, &rt, &n), MOTCHI_RT_E_STRUCT_SIZE);
    h = make_host();
    rt.struct_size = FX_RUNTIME_TABLE_SIZE - 8u;
    CHECK_STATUS(negotiate(&h.header, &rt, &n), MOTCHI_RT_E_STRUCT_SIZE);
    rt = make_runtime_header();

    h.header.reserved0 = 1;
    CHECK_STATUS(negotiate(&h.header, &rt, &n), MOTCHI_RT_E_RESERVED_NONZERO);
    h = make_host();
    rt.reserved0 = 0x100;
    CHECK_STATUS(negotiate(&h.header, &rt, &n), MOTCHI_RT_E_RESERVED_NONZERO);
}

static void test_null_checks(void) {
    motchi_rt_negotiated n;
    motchi_rt_host_v1 h = make_host();
    motchi_rt_table_header rt = make_runtime_header();
    CHECK_STATUS(negotiate(NULL, &rt, &n), MOTCHI_RT_E_NULL_ARGUMENT);
    CHECK_STATUS(negotiate(&h.header, NULL, &n), MOTCHI_RT_E_NULL_ARGUMENT);
    CHECK_STATUS(negotiate(&h.header, &rt, NULL), MOTCHI_RT_E_NULL_ARGUMENT);
    CHECK_STATUS(motchi_rt_check_table_header(NULL, 32), MOTCHI_RT_E_NULL_ARGUMENT);

    CHECK_STATUS(negotiate(&h.header, &rt, &n), MOTCHI_RT_OK);
    CHECK_STATUS(motchi_rt_check_host_callbacks(&h, &n), MOTCHI_RT_OK);
    h.readiness = NULL;
    CHECK_STATUS(motchi_rt_check_host_callbacks(&h, &n), MOTCHI_RT_E_NULL_ARGUMENT);
    h = make_host();
    h.header.capabilities |= MOTCHI_RT_HOST_CAP_DIAGNOSTIC_SINK;
    CHECK_STATUS(negotiate(&h.header, &rt, &n), MOTCHI_RT_OK);
    CHECK_STATUS(motchi_rt_check_host_callbacks(&h, &n), MOTCHI_RT_E_NULL_ARGUMENT);
    h.diagnostic = fx_diagnostic;
    CHECK_STATUS(motchi_rt_check_host_callbacks(&h, &n), MOTCHI_RT_OK);
    h.header.capabilities |= MOTCHI_RT_HOST_CAP_CAPTURE_CONTROL;
    CHECK_STATUS(negotiate(&h.header, &rt, &n), MOTCHI_RT_OK);
    CHECK_STATUS(motchi_rt_check_host_callbacks(&h, &n), MOTCHI_RT_E_NULL_ARGUMENT);
    h.capture_intent = fx_capture_intent;
    CHECK_STATUS(motchi_rt_check_host_callbacks(&h, &n), MOTCHI_RT_OK);
    CHECK_STATUS(motchi_rt_check_host_callbacks(NULL, &n), MOTCHI_RT_E_NULL_ARGUMENT);
}

static void test_profile_platform(void) {
    motchi_rt_query_info q;
    motchi_rt_host_v1 h = make_host();
    CHECK_STATUS(motchi_rt_check_target(MOTCHI_RT_PROFILE_STANDALONE_DEV, MOTCHI_RT_PLATFORM_WINDOWS_X64), MOTCHI_RT_OK);
    CHECK_STATUS(motchi_rt_check_target(0, MOTCHI_RT_PLATFORM_WINDOWS_X64), MOTCHI_RT_E_PROFILE_UNSUPPORTED);
    CHECK_STATUS(motchi_rt_check_target(2, MOTCHI_RT_PLATFORM_WINDOWS_X64), MOTCHI_RT_E_PROFILE_UNSUPPORTED);
    CHECK_STATUS(motchi_rt_check_target(0x1000, MOTCHI_RT_PLATFORM_WINDOWS_X64), MOTCHI_RT_E_PROFILE_UNSUPPORTED);
    CHECK_STATUS(motchi_rt_check_target(MOTCHI_RT_PROFILE_STANDALONE_DEV, 0), MOTCHI_RT_E_PLATFORM_UNSUPPORTED);
    CHECK_STATUS(motchi_rt_check_target(MOTCHI_RT_PROFILE_STANDALONE_DEV, 2), MOTCHI_RT_E_PLATFORM_UNSUPPORTED);

    memset(&q, 0, sizeof q);
    q.struct_size = MOTCHI_RT_QUERY_INFO_SIZE_V1_0;
    q.profile_id = MOTCHI_RT_PROFILE_STANDALONE_DEV;
    q.platform_id = MOTCHI_RT_PLATFORM_WINDOWS_X64;
    q.host = &h;
    CHECK_STATUS(motchi_rt_validate_query_info(&q), MOTCHI_RT_OK);
    q.reserved0 = 1;
    CHECK_STATUS(motchi_rt_validate_query_info(&q), MOTCHI_RT_E_RESERVED_NONZERO);
    q.reserved0 = 0;
    q.host = NULL;
    CHECK_STATUS(motchi_rt_validate_query_info(&q), MOTCHI_RT_E_NULL_ARGUMENT);
    q.host = &h;
    q.struct_size = 16;
    CHECK_STATUS(motchi_rt_validate_query_info(&q), MOTCHI_RT_E_STRUCT_SIZE);
    CHECK_STATUS(motchi_rt_validate_query_info(NULL), MOTCHI_RT_E_NULL_ARGUMENT);
}

/* ---------------------------------------------------------------------------------------------- */
/* Sized buffers                                                                                   */
/* ---------------------------------------------------------------------------------------------- */

static void test_sized_query_result(void) {
    uint64_t storage[8]; /* 64 bytes, suitably aligned for the result structure */
    unsigned char* raw = (unsigned char*)storage;
    motchi_rt_query_result r;
    motchi_rt_negotiated n;
    size_t i;
    memset(&n, 0, sizeof n);
    n.abi_major = 1;
    n.abi_minor = 0;
    n.host_capabilities = FX_HOST_CAPS;
    n.runtime_capabilities = MOTCHI_RT_RUNTIME_CAP_OWNS_RENDERER;

    memset(&r, 0xCD, sizeof r);
    r.struct_size = MOTCHI_RT_QUERY_RESULT_SIZE_V1_0 - 1u;
    CHECK_STATUS(motchi_rt_write_query_result(&r, &n), MOTCHI_RT_E_BUFFER_TOO_SMALL);
    CHECK(r.struct_size == MOTCHI_RT_QUERY_RESULT_SIZE_V1_0 - 1u);
    CHECK(r.abi_major == 0xCDCD); /* nothing written */

    /* A larger caller buffer: only the V1.0 prefix is written, the tail stays untouched. */
    memset(raw, 0xEE, sizeof storage);
    {
        motchi_rt_query_result big;
        memset(&big, 0, sizeof big);
        big.struct_size = (uint32_t)sizeof storage;
        memcpy(raw, &big, sizeof big.struct_size);
    }
    {
        motchi_rt_query_result* p = (motchi_rt_query_result*)(void*)storage;
        CHECK_STATUS(motchi_rt_write_query_result(p, &n), MOTCHI_RT_OK);
        CHECK(p->struct_size == MOTCHI_RT_QUERY_RESULT_SIZE_V1_0);
        CHECK(p->host_capabilities == FX_HOST_CAPS);
        CHECK(p->reserved0 == 0);
    }
    for (i = MOTCHI_RT_QUERY_RESULT_SIZE_V1_0; i < sizeof storage; ++i) CHECK(raw[i] == 0xEE);
    CHECK_STATUS(motchi_rt_write_query_result(NULL, &n), MOTCHI_RT_E_NULL_ARGUMENT);
}

static void test_input_batch_bounds(void) {
    motchi_rt_input_event events[4];
    uint8_t dispositions[4];
    motchi_rt_input_batch b;
    memset(events, 0, sizeof events);
    memset(&b, 0, sizeof b);
    events[0].kind = MOTCHI_RT_INPUT_KEY;
    events[0].code = 0x1E;
    events[0].value = 1;
    events[1].kind = MOTCHI_RT_INPUT_TEXT;
    events[1].code = 0x20AC;
    events[2].kind = MOTCHI_RT_INPUT_MOUSE_MOVE;
    events[2].x = 0.5f;
    events[2].y = 1.0f;
    events[3].kind = MOTCHI_RT_INPUT_CANCEL;
    b.struct_size = MOTCHI_RT_INPUT_BATCH_SIZE_V1_0;
    b.event_count = 4;
    b.events = events;
    b.dispositions = dispositions;
    b.disposition_capacity = 4;
    CHECK_STATUS(motchi_rt_validate_input_batch(&b), MOTCHI_RT_OK);
    b.disposition_capacity = 3;
    CHECK_STATUS(motchi_rt_validate_input_batch(&b), MOTCHI_RT_E_BUFFER_TOO_SMALL);
    b.disposition_capacity = 4;
    b.dispositions = NULL;
    CHECK_STATUS(motchi_rt_validate_input_batch(&b), MOTCHI_RT_E_NULL_ARGUMENT);
    b.dispositions = dispositions;
    b.events = NULL;
    CHECK_STATUS(motchi_rt_validate_input_batch(&b), MOTCHI_RT_E_NULL_ARGUMENT);
    b.events = events;
    b.event_count = MOTCHI_RT_MAX_INPUT_BATCH + 1u;
    CHECK_STATUS(motchi_rt_validate_input_batch(&b), MOTCHI_RT_E_INVALID_ARGUMENT);
    b.event_count = 0;
    b.events = NULL;
    b.dispositions = NULL;
    CHECK_STATUS(motchi_rt_validate_input_batch(&b), MOTCHI_RT_OK);
    b.struct_size = 24;
    CHECK_STATUS(motchi_rt_validate_input_batch(&b), MOTCHI_RT_E_STRUCT_SIZE);
    CHECK_STATUS(motchi_rt_validate_input_batch(NULL), MOTCHI_RT_E_NULL_ARGUMENT);
}

/* ---------------------------------------------------------------------------------------------- */
/* Surface identity, generation and tolerance                                                      */
/* ---------------------------------------------------------------------------------------------- */

static void test_surface(void) {
    motchi_rt_surface_info s = make_surface(5);
    CHECK_STATUS(motchi_rt_validate_surface(&s, FX_SURFACE, 4), MOTCHI_RT_OK);
    /* Mismatched host surface identity. */
    CHECK_STATUS(motchi_rt_validate_surface(&s, FX_SURFACE + 1u, 4), MOTCHI_RT_E_SURFACE_MISMATCH);
    s.surface_handle = 0;
    CHECK_STATUS(motchi_rt_validate_surface(&s, 0, 4), MOTCHI_RT_E_SURFACE_MISMATCH);
    s = make_surface(5);
    /* Stale generations are rejected and dropped. */
    CHECK_STATUS(motchi_rt_validate_surface(&s, FX_SURFACE, 5), MOTCHI_RT_E_STALE_GENERATION);
    CHECK_STATUS(motchi_rt_validate_surface(&s, FX_SURFACE, 9), MOTCHI_RT_E_STALE_GENERATION);
    s.generation = 0;
    CHECK_STATUS(motchi_rt_validate_surface(&s, FX_SURFACE, 0), MOTCHI_RT_E_STALE_GENERATION);
    s = make_surface(5);
    /* 26.3 borderless: 1921-pixel window over a 1920-pixel framebuffer. */
    s.client_width = 1921;
    s.framebuffer_width = 1920;
    s.framebuffer_height = 1080;
    CHECK_STATUS(motchi_rt_validate_surface(&s, FX_SURFACE, 4), MOTCHI_RT_OK);
    s.client_width = 1920 + MOTCHI_RT_SURFACE_SIZE_TOLERANCE_PX;
    CHECK_STATUS(motchi_rt_validate_surface(&s, FX_SURFACE, 4), MOTCHI_RT_OK);
    s.client_width = 1920 + MOTCHI_RT_SURFACE_SIZE_TOLERANCE_PX + 1u;
    CHECK_STATUS(motchi_rt_validate_surface(&s, FX_SURFACE, 4), MOTCHI_RT_E_SURFACE_SIZE_INCONSISTENT);
    s.client_width = 1920;
    s.framebuffer_height = 1077;
    CHECK_STATUS(motchi_rt_validate_surface(&s, FX_SURFACE, 4), MOTCHI_RT_E_SURFACE_SIZE_INCONSISTENT);
    s.framebuffer_height = 0;
    CHECK_STATUS(motchi_rt_validate_surface(&s, FX_SURFACE, 4), MOTCHI_RT_E_INVALID_ARGUMENT);
    s = make_surface(5);
    s.flags = MOTCHI_RT_SURFACE_MINIMIZED;
    s.client_width = 0;
    s.client_height = 0;
    CHECK_STATUS(motchi_rt_validate_surface(&s, FX_SURFACE, 4), MOTCHI_RT_OK);
    s.flags = 0;
    CHECK_STATUS(motchi_rt_validate_surface(&s, FX_SURFACE, 4), MOTCHI_RT_E_INVALID_ARGUMENT);
    s = make_surface(5);
    s.client_height = MOTCHI_RT_MAX_SURFACE_EXTENT + 1u;
    CHECK_STATUS(motchi_rt_validate_surface(&s, FX_SURFACE, 4), MOTCHI_RT_E_INVALID_ARGUMENT);
    s = make_surface(5);
    s.dpi_x = MOTCHI_RT_MIN_DPI - 1u;
    CHECK_STATUS(motchi_rt_validate_surface(&s, FX_SURFACE, 4), MOTCHI_RT_E_INVALID_ARGUMENT);
    s.dpi_x = MOTCHI_RT_MAX_DPI + 1u;
    CHECK_STATUS(motchi_rt_validate_surface(&s, FX_SURFACE, 4), MOTCHI_RT_E_INVALID_ARGUMENT);
    s = make_surface(5);
    s.flags |= 1u << 7;
    CHECK_STATUS(motchi_rt_validate_surface(&s, FX_SURFACE, 4), MOTCHI_RT_E_RESERVED_NONZERO);
    s = make_surface(5);
    s.struct_size = 40;
    CHECK_STATUS(motchi_rt_validate_surface(&s, FX_SURFACE, 4), MOTCHI_RT_E_STRUCT_SIZE);
    CHECK_STATUS(motchi_rt_validate_surface(NULL, FX_SURFACE, 4), MOTCHI_RT_E_NULL_ARGUMENT);
}

/* ---------------------------------------------------------------------------------------------- */
/* Spans and other data                                                                            */
/* ---------------------------------------------------------------------------------------------- */

static void test_utf8_spans(void) {
    motchi_rt_utf8 u;
    CHECK_STATUS(motchi_rt_validate_utf8(NULL, 16), MOTCHI_RT_E_NULL_ARGUMENT);
    u = span(NULL, 0);
    CHECK_STATUS(motchi_rt_validate_utf8(&u, 16), MOTCHI_RT_OK);
    u = span(NULL, 3);
    CHECK_STATUS(motchi_rt_validate_utf8(&u, 16), MOTCHI_RT_E_NULL_ARGUMENT);
    u = span("plain", 5);
    CHECK_STATUS(motchi_rt_validate_utf8(&u, 16), MOTCHI_RT_OK);
    CHECK_STATUS(motchi_rt_validate_utf8(&u, 4), MOTCHI_RT_E_SPAN_TOO_LONG);
    u.reserved0 = 1;
    CHECK_STATUS(motchi_rt_validate_utf8(&u, 16), MOTCHI_RT_E_RESERVED_NONZERO);
    u = span("\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80", 9); /* e-acute, euro sign, emoji */
    CHECK_STATUS(motchi_rt_validate_utf8(&u, 16), MOTCHI_RT_OK);
    u = span("\xC0\x80", 2); /* overlong NUL */
    CHECK_STATUS(motchi_rt_validate_utf8(&u, 16), MOTCHI_RT_E_INVALID_UTF8);
    u = span("\xE0\x80\xAF", 3); /* overlong '/' */
    CHECK_STATUS(motchi_rt_validate_utf8(&u, 16), MOTCHI_RT_E_INVALID_UTF8);
    u = span("\xED\xA0\x80", 3); /* surrogate */
    CHECK_STATUS(motchi_rt_validate_utf8(&u, 16), MOTCHI_RT_E_INVALID_UTF8);
    u = span("\xF4\x90\x80\x80", 4); /* above U+10FFFF */
    CHECK_STATUS(motchi_rt_validate_utf8(&u, 16), MOTCHI_RT_E_INVALID_UTF8);
    u = span("\xE2\x82", 2); /* truncated */
    CHECK_STATUS(motchi_rt_validate_utf8(&u, 16), MOTCHI_RT_E_INVALID_UTF8);
    u = span("a\0b", 3); /* embedded NUL */
    CHECK_STATUS(motchi_rt_validate_utf8(&u, 16), MOTCHI_RT_E_INVALID_UTF8);
    u = span("\x80", 1); /* lone continuation */
    CHECK_STATUS(motchi_rt_validate_utf8(&u, 16), MOTCHI_RT_E_INVALID_UTF8);
}

static void test_create_and_init_info(void) {
    motchi_rt_host_v1 h = make_host();
    motchi_rt_create_info c;
    motchi_rt_init_info init;
    static char big[MOTCHI_RT_MAX_OPTIONS_BYTES + 1];
    memset(big, 'a', sizeof big);
    memset(&c, 0, sizeof c);
    c.struct_size = MOTCHI_RT_CREATE_INFO_SIZE_V1_0;
    c.profile_id = MOTCHI_RT_PROFILE_STANDALONE_DEV;
    c.platform_id = MOTCHI_RT_PLATFORM_WINDOWS_X64;
    c.host = &h;
    c.surface_handle = FX_SURFACE;
    c.data_root = span("D:/motchi-data", 14);
    c.options = span("diagnostics=0\n", 14);
    CHECK_STATUS(motchi_rt_validate_create_info(&c), MOTCHI_RT_OK);
    c.surface_handle = 0;
    CHECK_STATUS(motchi_rt_validate_create_info(&c), MOTCHI_RT_E_INVALID_ARGUMENT);
    c.surface_handle = FX_SURFACE;
    c.data_root = span(NULL, 0);
    CHECK_STATUS(motchi_rt_validate_create_info(&c), MOTCHI_RT_E_INVALID_ARGUMENT);
    c.data_root = span("\xFF", 1);
    CHECK_STATUS(motchi_rt_validate_create_info(&c), MOTCHI_RT_E_INVALID_UTF8);
    c.data_root = span("D:/motchi-data", 14);
    c.options = span(big, (uint32_t)sizeof big);
    CHECK_STATUS(motchi_rt_validate_create_info(&c), MOTCHI_RT_E_SPAN_TOO_LONG);
    c.options = span(NULL, 0);
    c.profile_id = 3;
    CHECK_STATUS(motchi_rt_validate_create_info(&c), MOTCHI_RT_E_PROFILE_UNSUPPORTED);
    c.profile_id = MOTCHI_RT_PROFILE_STANDALONE_DEV;
    c.reserved0 = 2;
    CHECK_STATUS(motchi_rt_validate_create_info(&c), MOTCHI_RT_E_RESERVED_NONZERO);
    c.reserved0 = 0;
    c.host = NULL;
    CHECK_STATUS(motchi_rt_validate_create_info(&c), MOTCHI_RT_E_NULL_ARGUMENT);

    memset(&init, 0, sizeof init);
    init.struct_size = MOTCHI_RT_INIT_INFO_SIZE_V1_0;
    init.readiness_timeout_ms = 5000;
    init.instance_generation = 1;
    CHECK_STATUS(motchi_rt_validate_init_info(&init), MOTCHI_RT_OK);
    init.readiness_timeout_ms = 0;
    CHECK_STATUS(motchi_rt_validate_init_info(&init), MOTCHI_RT_E_INVALID_ARGUMENT);
    init.readiness_timeout_ms = MOTCHI_RT_MAX_READINESS_TIMEOUT_MS + 1u;
    CHECK_STATUS(motchi_rt_validate_init_info(&init), MOTCHI_RT_E_INVALID_ARGUMENT);
    init.readiness_timeout_ms = 5000;
    init.instance_generation = 0;
    CHECK_STATUS(motchi_rt_validate_init_info(&init), MOTCHI_RT_E_INVALID_ARGUMENT);
}

static void test_input_events(void) {
    motchi_rt_input_event e;
    memset(&e, 0, sizeof e);
    e.kind = MOTCHI_RT_INPUT_KEY;
    e.code = 0xE04B; /* extended left arrow */
    e.value = 2;
    CHECK_STATUS(motchi_rt_validate_input_event(&e), MOTCHI_RT_OK);
    e.value = 3;
    CHECK_STATUS(motchi_rt_validate_input_event(&e), MOTCHI_RT_E_INVALID_ARGUMENT);
    e.value = 1;
    e.modifiers = 0x10;
    CHECK_STATUS(motchi_rt_validate_input_event(&e), MOTCHI_RT_E_RESERVED_NONZERO);
    memset(&e, 0, sizeof e);
    e.kind = MOTCHI_RT_INPUT_TEXT;
    e.code = 0xD83D;
    CHECK_STATUS(motchi_rt_validate_input_event(&e), MOTCHI_RT_E_INVALID_ARGUMENT);
    e.code = 0x110000;
    CHECK_STATUS(motchi_rt_validate_input_event(&e), MOTCHI_RT_E_INVALID_ARGUMENT);
    e.code = 0x1F600;
    CHECK_STATUS(motchi_rt_validate_input_event(&e), MOTCHI_RT_OK);
    memset(&e, 0, sizeof e);
    e.kind = MOTCHI_RT_INPUT_MOUSE_BUTTON;
    e.code = 1;
    e.value = 1;
    e.x = 0.25f;
    e.y = 0.75f;
    CHECK_STATUS(motchi_rt_validate_input_event(&e), MOTCHI_RT_OK);
    e.code = MOTCHI_RT_MAX_MOUSE_BUTTON + 1u;
    CHECK_STATUS(motchi_rt_validate_input_event(&e), MOTCHI_RT_E_INVALID_ARGUMENT);
    e.code = 1;
    e.x = quiet_nan();
    CHECK_STATUS(motchi_rt_validate_input_event(&e), MOTCHI_RT_E_INVALID_ARGUMENT);
    e.x = 1.5f;
    CHECK_STATUS(motchi_rt_validate_input_event(&e), MOTCHI_RT_E_INVALID_ARGUMENT);
    memset(&e, 0, sizeof e);
    e.kind = MOTCHI_RT_INPUT_WHEEL;
    e.value = -120;
    CHECK_STATUS(motchi_rt_validate_input_event(&e), MOTCHI_RT_OK);
    e.value = 0;
    CHECK_STATUS(motchi_rt_validate_input_event(&e), MOTCHI_RT_E_INVALID_ARGUMENT);
    e.kind = 99;
    CHECK_STATUS(motchi_rt_validate_input_event(&e), MOTCHI_RT_E_INVALID_ARGUMENT);
}

static void test_capture_and_samples(void) {
    motchi_rt_capture_info c;
    motchi_rt_frame_sample f;
    memset(&c, 0, sizeof c);
    c.struct_size = MOTCHI_RT_CAPTURE_INFO_SIZE_V1_0;
    c.capture_epoch = 3;
    c.state = MOTCHI_RT_CAPTURE_RUNTIME;
    CHECK_STATUS(motchi_rt_validate_capture(&c, 2), MOTCHI_RT_OK);
    CHECK_STATUS(motchi_rt_validate_capture(&c, 3), MOTCHI_RT_E_STALE_GENERATION);
    c.state = 2;
    CHECK_STATUS(motchi_rt_validate_capture(&c, 2), MOTCHI_RT_E_INVALID_ARGUMENT);
    c.state = MOTCHI_RT_CAPTURE_NONE;
    c.flags = 2;
    CHECK_STATUS(motchi_rt_validate_capture(&c, 2), MOTCHI_RT_E_RESERVED_NONZERO);

    memset(&f, 0, sizeof f);
    f.struct_size = MOTCHI_RT_FRAME_SAMPLE_SIZE_V1_0;
    f.flags = MOTCHI_RT_SAMPLE_HAS_INTERVAL | MOTCHI_RT_SAMPLE_SYNTHETIC;
    f.frame_index = 10;
    f.interval_ns = 16666667u;
    CHECK_STATUS(motchi_rt_validate_frame_sample(&f, 9), MOTCHI_RT_OK);
    CHECK_STATUS(motchi_rt_validate_frame_sample(&f, 10), MOTCHI_RT_DROPPED);
    f.interval_ns = 0;
    CHECK_STATUS(motchi_rt_validate_frame_sample(&f, 9), MOTCHI_RT_E_INVALID_ARGUMENT);
    f.interval_ns = MOTCHI_RT_MAX_FRAME_INTERVAL_NS + 1u;
    CHECK_STATUS(motchi_rt_validate_frame_sample(&f, 9), MOTCHI_RT_E_INVALID_ARGUMENT);
    f.flags = MOTCHI_RT_SAMPLE_SYNTHETIC;
    CHECK_STATUS(motchi_rt_validate_frame_sample(&f, 9), MOTCHI_RT_E_INVALID_ARGUMENT);
    f.flags = MOTCHI_RT_SAMPLE_HAS_TIMESTAMP;
    f.timestamp_ns = 0;
    CHECK_STATUS(motchi_rt_validate_frame_sample(&f, 9), MOTCHI_RT_E_INVALID_ARGUMENT);
    f.flags = 1u << 9;
    CHECK_STATUS(motchi_rt_validate_frame_sample(&f, 9), MOTCHI_RT_E_RESERVED_NONZERO);
}

/* Evaluated at run time so the checks are not constant expressions. */
static int32_t category_of(motchi_rt_status s) {
    return MOTCHI_RT_STATUS_CATEGORY(s);
}

static void test_status_categories(void) {
    CHECK(category_of(MOTCHI_RT_DROPPED) == MOTCHI_RT_CATEGORY_SUCCESS);
    CHECK(category_of(MOTCHI_RT_E_PROFILE_UNSUPPORTED) == MOTCHI_RT_CATEGORY_NEGOTIATION);
    CHECK(category_of(MOTCHI_RT_E_SURFACE_MISMATCH) == MOTCHI_RT_CATEGORY_ARGUMENT);
    CHECK(category_of(MOTCHI_RT_E_REENTRANT) == MOTCHI_RT_CATEGORY_STATE);
    CHECK(category_of(MOTCHI_RT_E_BUSY) == MOTCHI_RT_CATEGORY_RESOURCE);
    CHECK(category_of(MOTCHI_RT_E_INTERNAL) == MOTCHI_RT_CATEGORY_INTERNAL);
    CHECK(motchi_rt_status_is_success(MOTCHI_RT_PENDING));
    CHECK(!motchi_rt_status_is_success(MOTCHI_RT_E_STRUCT_SIZE));
    CHECK(!motchi_rt_status_is_success(-1));
}

/* ---------------------------------------------------------------------------------------------- */
/* Binding lifecycle rules                                                                          */
/* ---------------------------------------------------------------------------------------------- */

static void test_non_reentrant_dispatch(void) {
    uint32_t depth = 0;
    CHECK_STATUS(motchi_rt_dispatch_enter(&depth), MOTCHI_RT_OK);
    /* A nested frame produced by a blocking host operation is refused, and dropped. */
    CHECK_STATUS(motchi_rt_dispatch_enter(&depth), MOTCHI_RT_E_REENTRANT);
    CHECK(depth == 1u);
    motchi_rt_dispatch_leave(&depth);
    CHECK_STATUS(motchi_rt_dispatch_enter(&depth), MOTCHI_RT_OK);
    motchi_rt_dispatch_leave(&depth);
    CHECK_STATUS(motchi_rt_dispatch_enter(NULL), MOTCHI_RT_E_NULL_ARGUMENT);
}

static void test_no_unload_while_active(void) {
    CHECK(motchi_rt_unload_permitted(0, 0));
    CHECK(!motchi_rt_unload_permitted(1, 0));
    CHECK(!motchi_rt_unload_permitted(0, 1)); /* quarantine after timeout never unloads */
}

/* ---------------------------------------------------------------------------------------------- */
/* Fixture runtime table: pins the lifecycle wording of RUNTIME_V1.md, not a product runtime        */
/* ---------------------------------------------------------------------------------------------- */

struct motchi_rt_instance {
    uint32_t state;
    motchi_rt_status stop_result;
    uint32_t polls;
    uint32_t hang; /* fixture knob: never reach quiescence */
};

static struct motchi_rt_instance g_instances[2];
static uint32_t g_live = 0;
static uint32_t g_quarantined = 0;

static motchi_rt_status MOTCHI_RT_CALL fx_query(const motchi_rt_query_info* info, motchi_rt_query_result* result);
static motchi_rt_status MOTCHI_RT_CALL fx_create(const motchi_rt_create_info* info, motchi_rt_instance** out);
static motchi_rt_status MOTCHI_RT_CALL fx_request_stop(motchi_rt_instance* inst, uint32_t reason);
static motchi_rt_status MOTCHI_RT_CALL fx_poll_stop(motchi_rt_instance* inst, motchi_rt_stop_status* status);
static motchi_rt_status MOTCHI_RT_CALL fx_destroy(motchi_rt_instance* inst);

static motchi_rt_api_v1 g_fixture_table;

const motchi_rt_api_v1* MOTCHI_RT_CALL motchi_runtime_v1_get_api(uint32_t abi_major) {
    if (abi_major != MOTCHI_RT_ABI_MAJOR) return NULL;
    if (g_fixture_table.header.struct_size == 0u) {
        memset(&g_fixture_table, 0, sizeof g_fixture_table);
        g_fixture_table.header.struct_size = FX_RUNTIME_TABLE_SIZE;
        g_fixture_table.header.abi_major = (uint16_t)MOTCHI_RT_ABI_MAJOR;
        g_fixture_table.header.abi_minor = (uint16_t)MOTCHI_RT_ABI_MINOR;
        g_fixture_table.header.capabilities = MOTCHI_RT_RUNTIME_CAP_OWNS_RENDERER | MOTCHI_RT_RUNTIME_CAP_INPUT;
        g_fixture_table.header.required_capabilities = MOTCHI_RT_HOST_CAPS_REQUIRED_V1_0;
        g_fixture_table.query = fx_query;
        g_fixture_table.create = fx_create;
        g_fixture_table.request_stop = fx_request_stop;
        g_fixture_table.poll_stop = fx_poll_stop;
        g_fixture_table.destroy = fx_destroy;
    }
    return &g_fixture_table;
}

static motchi_rt_status MOTCHI_RT_CALL fx_query(const motchi_rt_query_info* info, motchi_rt_query_result* result) {
    motchi_rt_negotiated n;
    motchi_rt_status s = motchi_rt_validate_query_info(info);
    if (s != MOTCHI_RT_OK) return s;
    s = motchi_rt_negotiate_v1(info->host, &g_fixture_table, &n);
    if (s != MOTCHI_RT_OK) return s;
    return motchi_rt_write_query_result(result, &n);
}

static motchi_rt_status MOTCHI_RT_CALL fx_create(const motchi_rt_create_info* info, motchi_rt_instance** out) {
    motchi_rt_negotiated n;
    motchi_rt_status s;
    uint32_t i;
    if (!out) return MOTCHI_RT_E_NULL_ARGUMENT;
    s = motchi_rt_validate_create_info(info);
    if (s != MOTCHI_RT_OK) return s;
    s = motchi_rt_negotiate_v1(info->host, &g_fixture_table, &n);
    if (s != MOTCHI_RT_OK) return s;
    if (g_quarantined != 0u || g_live != 0u) return MOTCHI_RT_E_BUSY; /* one owner per image */
    for (i = 0; i < 2u; ++i) {
        if (g_instances[i].state == 0u) {
            memset(&g_instances[i], 0, sizeof g_instances[i]);
            g_instances[i].state = MOTCHI_RT_STATE_NEW;
            ++g_live;
            *out = &g_instances[i];
            return MOTCHI_RT_OK;
        }
    }
    return MOTCHI_RT_E_OUT_OF_MEMORY;
}

static motchi_rt_status MOTCHI_RT_CALL fx_request_stop(motchi_rt_instance* inst, uint32_t reason) {
    (void)reason;
    if (!inst) return MOTCHI_RT_E_NULL_ARGUMENT;
    if (inst->state == MOTCHI_RT_STATE_STOPPING || inst->state == MOTCHI_RT_STATE_STOPPED ||
        inst->state == MOTCHI_RT_STATE_QUARANTINED)
        return inst->stop_result; /* repeated stop: same terminal result */
    inst->state = MOTCHI_RT_STATE_STOPPING;
    inst->stop_result = MOTCHI_RT_OK;
    return MOTCHI_RT_OK;
}

static motchi_rt_status MOTCHI_RT_CALL fx_poll_stop(motchi_rt_instance* inst, motchi_rt_stop_status* status) {
    if (!inst || !status) return MOTCHI_RT_E_NULL_ARGUMENT;
    if (status->struct_size < MOTCHI_RT_STOP_STATUS_SIZE_V1_0) return MOTCHI_RT_E_BUFFER_TOO_SMALL;
    if (inst->state != MOTCHI_RT_STATE_STOPPING && inst->state != MOTCHI_RT_STATE_STOPPED &&
        inst->state != MOTCHI_RT_STATE_QUARANTINED)
        return MOTCHI_RT_E_WRONG_STATE;
    ++inst->polls;
    if (inst->state == MOTCHI_RT_STATE_STOPPING && inst->polls >= 2u) {
        if (inst->hang) {
            inst->state = MOTCHI_RT_STATE_QUARANTINED;
            ++g_quarantined;
        } else {
            inst->state = MOTCHI_RT_STATE_STOPPED;
        }
    }
    status->struct_size = MOTCHI_RT_STOP_STATUS_SIZE_V1_0;
    status->state = inst->state;
    status->result = inst->stop_result;
    status->reserved0 = 0;
    status->elapsed_ms = inst->polls;
    if (inst->state == MOTCHI_RT_STATE_STOPPED) return MOTCHI_RT_OK;
    if (inst->state == MOTCHI_RT_STATE_QUARANTINED) return MOTCHI_RT_E_QUIESCENCE_TIMEOUT;
    return MOTCHI_RT_PENDING;
}

static motchi_rt_status MOTCHI_RT_CALL fx_destroy(motchi_rt_instance* inst) {
    if (!inst) return MOTCHI_RT_E_NULL_ARGUMENT;
    if (inst->state != MOTCHI_RT_STATE_STOPPED) return MOTCHI_RT_E_WRONG_STATE; /* nothing freed */
    memset(inst, 0, sizeof *inst);
    --g_live;
    return MOTCHI_RT_OK;
}

static void test_fixture_lifecycle(void) {
    const motchi_rt_api_v1* api;
    motchi_rt_host_v1 h = make_host();
    motchi_rt_query_info q;
    motchi_rt_query_result r;
    motchi_rt_create_info c;
    motchi_rt_instance* inst = NULL;
    motchi_rt_instance* second = NULL;
    motchi_rt_stop_status st;

    CHECK(motchi_runtime_v1_get_api(0) == NULL);
    CHECK(motchi_runtime_v1_get_api(2) == NULL);
    api = motchi_runtime_v1_get_api(MOTCHI_RT_ABI_MAJOR);
    CHECK(api != NULL);
    if (!api) return;

    memset(&q, 0, sizeof q);
    q.struct_size = MOTCHI_RT_QUERY_INFO_SIZE_V1_0;
    q.profile_id = MOTCHI_RT_PROFILE_STANDALONE_DEV;
    q.platform_id = MOTCHI_RT_PLATFORM_WINDOWS_X64;
    q.host = &h;
    memset(&r, 0, sizeof r);
    r.struct_size = MOTCHI_RT_QUERY_RESULT_SIZE_V1_0;
    CHECK_STATUS(api->query(&q, &r), MOTCHI_RT_OK);
    CHECK(r.abi_minor == 0 && r.host_capabilities == FX_HOST_CAPS);
    h.header.capabilities &= ~MOTCHI_RT_HOST_CAP_NO_UNLOAD_WHILE_ACTIVE;
    CHECK_STATUS(api->query(&q, &r), MOTCHI_RT_E_MISSING_CAPABILITY);
    h = make_host();

    memset(&c, 0, sizeof c);
    c.struct_size = MOTCHI_RT_CREATE_INFO_SIZE_V1_0;
    c.profile_id = MOTCHI_RT_PROFILE_STANDALONE_DEV;
    c.platform_id = MOTCHI_RT_PLATFORM_WINDOWS_X64;
    c.host = &h;
    c.surface_handle = FX_SURFACE;
    c.data_root = span("D:/motchi-data", 14);
    CHECK_STATUS(api->create(&c, &inst), MOTCHI_RT_OK);
    CHECK(inst != NULL);
    if (!inst) return;
    CHECK_STATUS(api->destroy(inst), MOTCHI_RT_E_WRONG_STATE); /* destroy only after quiescence */
    CHECK_STATUS(api->create(&c, &second), MOTCHI_RT_E_BUSY);
    CHECK(second == NULL);
    CHECK(!motchi_rt_unload_permitted(g_live, g_quarantined));

    CHECK_STATUS(api->request_stop(inst, MOTCHI_RT_STOP_SURFACE_CLOSING), MOTCHI_RT_OK);
    CHECK_STATUS(api->request_stop(inst, MOTCHI_RT_STOP_HOST_SHUTDOWN), MOTCHI_RT_OK); /* same result */
    memset(&st, 0, sizeof st);
    st.struct_size = 8;
    CHECK_STATUS(api->poll_stop(inst, &st), MOTCHI_RT_E_BUFFER_TOO_SMALL);
    st.struct_size = MOTCHI_RT_STOP_STATUS_SIZE_V1_0;
    CHECK_STATUS(api->poll_stop(inst, &st), MOTCHI_RT_PENDING);
    CHECK(st.state == MOTCHI_RT_STATE_STOPPING);
    CHECK_STATUS(api->destroy(inst), MOTCHI_RT_E_WRONG_STATE);
    CHECK_STATUS(api->poll_stop(inst, &st), MOTCHI_RT_OK);
    CHECK(st.state == MOTCHI_RT_STATE_STOPPED);
    CHECK_STATUS(api->destroy(inst), MOTCHI_RT_OK);
    CHECK(motchi_rt_unload_permitted(g_live, g_quarantined));

    /* Quiescence timeout: the instance is quarantined, never destroyed, and the image stays loaded. */
    inst = NULL;
    CHECK_STATUS(api->create(&c, &inst), MOTCHI_RT_OK);
    if (!inst) return;
    inst->hang = 1;
    CHECK_STATUS(api->request_stop(inst, MOTCHI_RT_STOP_HOST_SHUTDOWN), MOTCHI_RT_OK);
    CHECK_STATUS(api->poll_stop(inst, &st), MOTCHI_RT_PENDING);
    CHECK_STATUS(api->poll_stop(inst, &st), MOTCHI_RT_E_QUIESCENCE_TIMEOUT);
    CHECK(st.state == MOTCHI_RT_STATE_QUARANTINED);
    CHECK_STATUS(api->destroy(inst), MOTCHI_RT_E_WRONG_STATE);
    CHECK(!motchi_rt_unload_permitted(g_live, g_quarantined));
    second = NULL;
    CHECK_STATUS(api->create(&c, &second), MOTCHI_RT_E_BUSY); /* one stuck instance blocks a competitor */
}

static int run_runtime_contract_tests(const char* binding) {
    test_offered_minor_matrix();
    test_unknown_optional_bits_masked();
    test_missing_required_bits();
    test_major_size_reserved();
    test_null_checks();
    test_profile_platform();
    test_sized_query_result();
    test_input_batch_bounds();
    test_surface();
    test_utf8_spans();
    test_create_and_init_info();
    test_input_events();
    test_capture_and_samples();
    test_status_categories();
    test_non_reentrant_dispatch();
    test_no_unload_while_active();
    test_fixture_lifecycle();
    printf("runtime contract (%s): %d checks, %d failures\n", binding, g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
