/*
 * Motchi Runtime V1 -- reference negotiation and validation helpers.
 *
 * Normative companion of runtime_v1.h (RUNTIME_V1.md, "Negotiation" and "Validation"). Pure functions:
 * no allocation, no I/O, no global state, no OS types. Both the host and the runtime may use them so the
 * two sides apply identical rules; contract tests pin their behavior. Compiles as C11 and C++20.
 */
#ifndef MOTCHI_RUNTIME_V1_REFERENCE_H
#define MOTCHI_RUNTIME_V1_REFERENCE_H

#include "motchi/runtime_v1.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Result of a successful negotiation. */
typedef struct motchi_rt_negotiated {
    uint16_t abi_major;
    uint16_t abi_minor;
    uint32_t reserved0;
    uint64_t host_capabilities;    /* host offer masked to bits known at abi_minor */
    uint64_t runtime_capabilities; /* runtime offer masked to bits known at abi_minor */
} motchi_rt_negotiated;

static inline int motchi_rt_status_is_success(motchi_rt_status s) {
    return s >= 0 && s < 100;
}

static inline uint64_t motchi_rt_known_host_caps(uint16_t minor) {
    (void)minor; /* V1.0 is the only minor defined so far; later minors append bits */
    return MOTCHI_RT_HOST_CAPS_KNOWN_V1_0;
}

static inline uint64_t motchi_rt_known_runtime_caps(uint16_t minor) {
    (void)minor;
    return MOTCHI_RT_RUNTIME_CAPS_KNOWN_V1_0;
}

/* Size checks shared by every sized structure. */
static inline motchi_rt_status motchi_rt_check_struct_size(uint32_t struct_size, uint32_t min_size) {
    if (struct_size < min_size || struct_size > MOTCHI_RT_MAX_STRUCT_SIZE) return MOTCHI_RT_E_STRUCT_SIZE;
    return MOTCHI_RT_OK;
}

static inline motchi_rt_status motchi_rt_check_table_header(const motchi_rt_table_header* h, uint32_t min_size) {
    motchi_rt_status s;
    if (!h) return MOTCHI_RT_E_NULL_ARGUMENT;
    s = motchi_rt_check_struct_size(h->struct_size, min_size);
    if (s != MOTCHI_RT_OK) return s;
    if (h->reserved0 != 0u) return MOTCHI_RT_E_RESERVED_NONZERO;
    if (h->abi_major != MOTCHI_RT_ABI_MAJOR) return MOTCHI_RT_E_ABI_MAJOR_UNSUPPORTED;
    return MOTCHI_RT_OK;
}

/* Header negotiation. host_min_size / runtime_min_size are the V1.0 sizes of the respective tables.
   Order of checks is normative: null, size, reserved, major, then capabilities. */
static inline motchi_rt_status motchi_rt_negotiate_headers(const motchi_rt_table_header* host, uint32_t host_min_size,
                                                           const motchi_rt_table_header* runtime,
                                                           uint32_t runtime_min_size, motchi_rt_negotiated* out) {
    motchi_rt_status s;
    uint16_t minor;
    uint64_t host_known, runtime_known, runtime_requires;
    if (!host || !runtime || !out) return MOTCHI_RT_E_NULL_ARGUMENT;
    s = motchi_rt_check_table_header(host, host_min_size);
    if (s != MOTCHI_RT_OK) return s;
    s = motchi_rt_check_table_header(runtime, runtime_min_size);
    if (s != MOTCHI_RT_OK) return s;

    minor = host->abi_minor < runtime->abi_minor ? host->abi_minor : runtime->abi_minor;
    host_known = host->capabilities & motchi_rt_known_host_caps(minor);
    runtime_known = runtime->capabilities & motchi_rt_known_runtime_caps(minor);

    /* The binding lifecycle assertions are required whatever the runtime table declares. A required bit
       the negotiated minor does not define can never be satisfied. */
    runtime_requires = runtime->required_capabilities | MOTCHI_RT_HOST_CAPS_REQUIRED_V1_0;
    if ((runtime_requires & ~host_known) != 0u) return MOTCHI_RT_E_MISSING_CAPABILITY;
    if ((host->required_capabilities & ~runtime_known) != 0u) return MOTCHI_RT_E_MISSING_CAPABILITY;

    out->abi_major = (uint16_t)MOTCHI_RT_ABI_MAJOR;
    out->abi_minor = minor;
    out->reserved0 = 0u;
    out->host_capabilities = host_known;
    out->runtime_capabilities = runtime_known;
    return MOTCHI_RT_OK;
}

/* Host callback presence, checked against the negotiated capabilities. */
static inline motchi_rt_status motchi_rt_check_host_callbacks(const motchi_rt_host_v1* host,
                                                              const motchi_rt_negotiated* n) {
    if (!host || !n) return MOTCHI_RT_E_NULL_ARGUMENT;
    if (!host->readiness) return MOTCHI_RT_E_NULL_ARGUMENT;
    if ((n->host_capabilities & MOTCHI_RT_HOST_CAP_DIAGNOSTIC_SINK) != 0u && !host->diagnostic)
        return MOTCHI_RT_E_NULL_ARGUMENT;
    if ((n->host_capabilities & MOTCHI_RT_HOST_CAP_CAPTURE_CONTROL) != 0u && !host->capture_intent)
        return MOTCHI_RT_E_NULL_ARGUMENT;
    return MOTCHI_RT_OK;
}

static inline motchi_rt_status motchi_rt_negotiate_v1(const motchi_rt_host_v1* host, const motchi_rt_api_v1* api,
                                                      motchi_rt_negotiated* out) {
    motchi_rt_status s;
    if (!host || !api || !out) return MOTCHI_RT_E_NULL_ARGUMENT;
    s = motchi_rt_negotiate_headers(&host->header, MOTCHI_RT_HOST_SIZE_V1_0, &api->header,
                                    MOTCHI_RT_API_SIZE_V1_0, out);
    if (s != MOTCHI_RT_OK) return s;
    return motchi_rt_check_host_callbacks(host, out);
}

static inline motchi_rt_status motchi_rt_check_target(uint32_t profile_id, uint32_t platform_id) {
    if (platform_id != MOTCHI_RT_PLATFORM_WINDOWS_X64) return MOTCHI_RT_E_PLATFORM_UNSUPPORTED;
    if (profile_id != MOTCHI_RT_PROFILE_STANDALONE_DEV) return MOTCHI_RT_E_PROFILE_UNSUPPORTED;
    return MOTCHI_RT_OK;
}

/* Strict UTF-8 (RFC 3629): no overlong forms, surrogates, values above U+10FFFF, truncation or U+0000. */
static inline motchi_rt_status motchi_rt_validate_utf8(const motchi_rt_utf8* span, uint32_t max_bytes) {
    uint32_t i = 0;
    const unsigned char* p;
    if (!span) return MOTCHI_RT_E_NULL_ARGUMENT;
    if (span->reserved0 != 0u) return MOTCHI_RT_E_RESERVED_NONZERO;
    if (span->size == 0u) return MOTCHI_RT_OK;
    if (!span->data) return MOTCHI_RT_E_NULL_ARGUMENT;
    if (span->size > max_bytes) return MOTCHI_RT_E_SPAN_TOO_LONG;
    p = (const unsigned char*)span->data;
    while (i < span->size) {
        uint32_t b0 = p[i], need, cp, k;
        if (b0 == 0u) return MOTCHI_RT_E_INVALID_UTF8;
        if (b0 < 0x80u) {
            ++i;
            continue;
        }
        if (b0 >= 0xC2u && b0 <= 0xDFu) {
            need = 1u;
            cp = b0 & 0x1Fu;
        } else if (b0 >= 0xE0u && b0 <= 0xEFu) {
            need = 2u;
            cp = b0 & 0x0Fu;
        } else if (b0 >= 0xF0u && b0 <= 0xF4u) {
            need = 3u;
            cp = b0 & 0x07u;
        } else {
            return MOTCHI_RT_E_INVALID_UTF8;
        }
        if (span->size - i <= need) return MOTCHI_RT_E_INVALID_UTF8;
        for (k = 1u; k <= need; ++k) {
            uint32_t b = p[i + k];
            if ((b & 0xC0u) != 0x80u) return MOTCHI_RT_E_INVALID_UTF8;
            cp = (cp << 6) | (b & 0x3Fu);
        }
        if ((need == 2u && cp < 0x800u) || (need == 3u && (cp < 0x10000u || cp > 0x10FFFFu)))
            return MOTCHI_RT_E_INVALID_UTF8;
        if (cp >= 0xD800u && cp <= 0xDFFFu) return MOTCHI_RT_E_INVALID_UTF8;
        i += need + 1u;
    }
    return MOTCHI_RT_OK;
}

static inline motchi_rt_status motchi_rt_validate_query_info(const motchi_rt_query_info* info) {
    motchi_rt_status s;
    if (!info) return MOTCHI_RT_E_NULL_ARGUMENT;
    s = motchi_rt_check_struct_size(info->struct_size, MOTCHI_RT_QUERY_INFO_SIZE_V1_0);
    if (s != MOTCHI_RT_OK) return s;
    if (info->reserved0 != 0u) return MOTCHI_RT_E_RESERVED_NONZERO;
    if (!info->host) return MOTCHI_RT_E_NULL_ARGUMENT;
    return motchi_rt_check_target(info->profile_id, info->platform_id);
}

/* Writes a negotiated result into a caller-sized buffer. */
static inline motchi_rt_status motchi_rt_write_query_result(motchi_rt_query_result* out, const motchi_rt_negotiated* n) {
    if (!out || !n) return MOTCHI_RT_E_NULL_ARGUMENT;
    if (out->struct_size < MOTCHI_RT_QUERY_RESULT_SIZE_V1_0) return MOTCHI_RT_E_BUFFER_TOO_SMALL;
    /* Only the V1.0 prefix is defined; bytes beyond it are left untouched. */
    out->struct_size = MOTCHI_RT_QUERY_RESULT_SIZE_V1_0;
    out->abi_major = n->abi_major;
    out->abi_minor = n->abi_minor;
    out->host_capabilities = n->host_capabilities;
    out->runtime_capabilities = n->runtime_capabilities;
    out->reserved0 = 0u;
    return MOTCHI_RT_OK;
}

static inline motchi_rt_status motchi_rt_validate_create_info(const motchi_rt_create_info* info) {
    motchi_rt_status s;
    if (!info) return MOTCHI_RT_E_NULL_ARGUMENT;
    s = motchi_rt_check_struct_size(info->struct_size, MOTCHI_RT_CREATE_INFO_SIZE_V1_0);
    if (s != MOTCHI_RT_OK) return s;
    if (info->reserved0 != 0u) return MOTCHI_RT_E_RESERVED_NONZERO;
    if (!info->host) return MOTCHI_RT_E_NULL_ARGUMENT;
    s = motchi_rt_check_target(info->profile_id, info->platform_id);
    if (s != MOTCHI_RT_OK) return s;
    if (info->surface_handle == 0u) return MOTCHI_RT_E_INVALID_ARGUMENT;
    if (info->data_root.size == 0u) return MOTCHI_RT_E_INVALID_ARGUMENT;
    s = motchi_rt_validate_utf8(&info->data_root, MOTCHI_RT_MAX_DATA_ROOT_BYTES);
    if (s != MOTCHI_RT_OK) return s;
    return motchi_rt_validate_utf8(&info->options, MOTCHI_RT_MAX_OPTIONS_BYTES);
}

static inline motchi_rt_status motchi_rt_validate_init_info(const motchi_rt_init_info* info) {
    motchi_rt_status s;
    if (!info) return MOTCHI_RT_E_NULL_ARGUMENT;
    s = motchi_rt_check_struct_size(info->struct_size, MOTCHI_RT_INIT_INFO_SIZE_V1_0);
    if (s != MOTCHI_RT_OK) return s;
    if (info->instance_generation == 0u) return MOTCHI_RT_E_INVALID_ARGUMENT;
    if (info->readiness_timeout_ms == 0u || info->readiness_timeout_ms > MOTCHI_RT_MAX_READINESS_TIMEOUT_MS)
        return MOTCHI_RT_E_INVALID_ARGUMENT;
    return MOTCHI_RT_OK;
}

static inline uint32_t motchi_rt_abs_diff_u32(uint32_t a, uint32_t b) {
    return a > b ? a - b : b - a;
}

/* Surface validation. approved_handle comes from create_info; last_generation is the last accepted
   surface generation (0 before the first). Order: null, size, flags, identity, generation, extents. */
static inline motchi_rt_status motchi_rt_validate_surface(const motchi_rt_surface_info* s, uint64_t approved_handle,
                                                          uint64_t last_generation) {
    motchi_rt_status st;
    uint32_t minimized;
    if (!s) return MOTCHI_RT_E_NULL_ARGUMENT;
    st = motchi_rt_check_struct_size(s->struct_size, MOTCHI_RT_SURFACE_INFO_SIZE_V1_0);
    if (st != MOTCHI_RT_OK) return st;
    if ((s->flags & ~MOTCHI_RT_SURFACE_FLAGS_KNOWN_V1_0) != 0u) return MOTCHI_RT_E_RESERVED_NONZERO;
    if (s->surface_handle == 0u || s->surface_handle != approved_handle) return MOTCHI_RT_E_SURFACE_MISMATCH;
    if (s->generation == 0u || s->generation <= last_generation) return MOTCHI_RT_E_STALE_GENERATION;

    minimized = s->flags & MOTCHI_RT_SURFACE_MINIMIZED;
    if (s->client_width == 0u || s->client_height == 0u) {
        if (!minimized || s->client_width != 0u || s->client_height != 0u) return MOTCHI_RT_E_INVALID_ARGUMENT;
    } else if (s->client_width > MOTCHI_RT_MAX_SURFACE_EXTENT || s->client_height > MOTCHI_RT_MAX_SURFACE_EXTENT) {
        return MOTCHI_RT_E_INVALID_ARGUMENT;
    }
    if ((s->framebuffer_width == 0u) != (s->framebuffer_height == 0u)) return MOTCHI_RT_E_INVALID_ARGUMENT;
    if (s->framebuffer_width != 0u && s->client_width != 0u) {
        if (motchi_rt_abs_diff_u32(s->framebuffer_width, s->client_width) > MOTCHI_RT_SURFACE_SIZE_TOLERANCE_PX ||
            motchi_rt_abs_diff_u32(s->framebuffer_height, s->client_height) > MOTCHI_RT_SURFACE_SIZE_TOLERANCE_PX)
            return MOTCHI_RT_E_SURFACE_SIZE_INCONSISTENT;
    }
    if (s->dpi_x < MOTCHI_RT_MIN_DPI || s->dpi_x > MOTCHI_RT_MAX_DPI || s->dpi_y < MOTCHI_RT_MIN_DPI ||
        s->dpi_y > MOTCHI_RT_MAX_DPI)
        return MOTCHI_RT_E_INVALID_ARGUMENT;
    return MOTCHI_RT_OK;
}

static inline int motchi_rt_unit_interval(float v) {
    return v >= 0.0f && v <= 1.0f; /* false for NaN */
}

static inline motchi_rt_status motchi_rt_validate_input_event(const motchi_rt_input_event* e) {
    if ((e->modifiers & ~MOTCHI_RT_MODS_KNOWN_V1_0) != 0u) return MOTCHI_RT_E_RESERVED_NONZERO;
    switch (e->kind) {
    case MOTCHI_RT_INPUT_KEY:
        if (e->code == 0u || e->code > 0xE0FFu) return MOTCHI_RT_E_INVALID_ARGUMENT;
        if (e->value < 0 || e->value > 2) return MOTCHI_RT_E_INVALID_ARGUMENT;
        return MOTCHI_RT_OK;
    case MOTCHI_RT_INPUT_TEXT:
        if (e->code == 0u || e->code > 0x10FFFFu || (e->code >= 0xD800u && e->code <= 0xDFFFu))
            return MOTCHI_RT_E_INVALID_ARGUMENT;
        return MOTCHI_RT_OK;
    case MOTCHI_RT_INPUT_MOUSE_MOVE:
        return motchi_rt_unit_interval(e->x) && motchi_rt_unit_interval(e->y) ? MOTCHI_RT_OK
                                                                            : MOTCHI_RT_E_INVALID_ARGUMENT;
    case MOTCHI_RT_INPUT_MOUSE_BUTTON:
        if (e->code == 0u || e->code > MOTCHI_RT_MAX_MOUSE_BUTTON) return MOTCHI_RT_E_INVALID_ARGUMENT;
        if (e->value != 0 && e->value != 1) return MOTCHI_RT_E_INVALID_ARGUMENT;
        return motchi_rt_unit_interval(e->x) && motchi_rt_unit_interval(e->y) ? MOTCHI_RT_OK
                                                                            : MOTCHI_RT_E_INVALID_ARGUMENT;
    case MOTCHI_RT_INPUT_WHEEL:
        if (e->code > 1u || e->value == 0) return MOTCHI_RT_E_INVALID_ARGUMENT;
        return MOTCHI_RT_OK;
    case MOTCHI_RT_INPUT_CANCEL:
        return MOTCHI_RT_OK;
    default:
        return MOTCHI_RT_E_INVALID_ARGUMENT;
    }
}

/* Structural batch validation. Nothing is processed when this fails. */
static inline motchi_rt_status motchi_rt_validate_input_batch(const motchi_rt_input_batch* b) {
    motchi_rt_status s;
    uint32_t i;
    if (!b) return MOTCHI_RT_E_NULL_ARGUMENT;
    s = motchi_rt_check_struct_size(b->struct_size, MOTCHI_RT_INPUT_BATCH_SIZE_V1_0);
    if (s != MOTCHI_RT_OK) return s;
    if (b->event_count > MOTCHI_RT_MAX_INPUT_BATCH) return MOTCHI_RT_E_INVALID_ARGUMENT;
    if (b->event_count == 0u) return MOTCHI_RT_OK;
    if (!b->events || !b->dispositions) return MOTCHI_RT_E_NULL_ARGUMENT;
    if (b->disposition_capacity < b->event_count) return MOTCHI_RT_E_BUFFER_TOO_SMALL;
    for (i = 0; i < b->event_count; ++i) {
        s = motchi_rt_validate_input_event(&b->events[i]);
        if (s != MOTCHI_RT_OK) return s;
    }
    return MOTCHI_RT_OK;
}

static inline motchi_rt_status motchi_rt_validate_capture(const motchi_rt_capture_info* c, uint32_t last_epoch) {
    motchi_rt_status s;
    if (!c) return MOTCHI_RT_E_NULL_ARGUMENT;
    s = motchi_rt_check_struct_size(c->struct_size, MOTCHI_RT_CAPTURE_INFO_SIZE_V1_0);
    if (s != MOTCHI_RT_OK) return s;
    if ((c->flags & ~MOTCHI_RT_CAPTURE_FLAGS_KNOWN_V1_0) != 0u) return MOTCHI_RT_E_RESERVED_NONZERO;
    if (c->state != MOTCHI_RT_CAPTURE_NONE && c->state != MOTCHI_RT_CAPTURE_RUNTIME) return MOTCHI_RT_E_INVALID_ARGUMENT;
    if (c->capture_epoch == 0u || c->capture_epoch <= last_epoch) return MOTCHI_RT_E_STALE_GENERATION;
    return MOTCHI_RT_OK;
}

/* Frame samples: stale or duplicate samples are dropped (success category), malformed ones rejected. */
static inline motchi_rt_status motchi_rt_validate_frame_sample(const motchi_rt_frame_sample* f, uint64_t last_index) {
    motchi_rt_status s;
    uint32_t timing;
    if (!f) return MOTCHI_RT_E_NULL_ARGUMENT;
    s = motchi_rt_check_struct_size(f->struct_size, MOTCHI_RT_FRAME_SAMPLE_SIZE_V1_0);
    if (s != MOTCHI_RT_OK) return s;
    if ((f->flags & ~MOTCHI_RT_SAMPLE_FLAGS_KNOWN_V1_0) != 0u) return MOTCHI_RT_E_RESERVED_NONZERO;
    timing = f->flags & (MOTCHI_RT_SAMPLE_HAS_TIMESTAMP | MOTCHI_RT_SAMPLE_HAS_INTERVAL);
    if (timing == 0u) return MOTCHI_RT_E_INVALID_ARGUMENT;
    if ((f->flags & MOTCHI_RT_SAMPLE_HAS_INTERVAL) != 0u &&
        (f->interval_ns == 0u || f->interval_ns > MOTCHI_RT_MAX_FRAME_INTERVAL_NS))
        return MOTCHI_RT_E_INVALID_ARGUMENT;
    if ((f->flags & MOTCHI_RT_SAMPLE_HAS_TIMESTAMP) != 0u && f->timestamp_ns == 0u) return MOTCHI_RT_E_INVALID_ARGUMENT;
    if (f->frame_index <= last_index) return MOTCHI_RT_DROPPED;
    return MOTCHI_RT_OK;
}

/* Non-reentrancy guard for one instance's dispatch thread. A host event that arrives while another host
   event is being dispatched (nested frames from a blocking host operation) is refused and dropped. */
static inline motchi_rt_status motchi_rt_dispatch_enter(uint32_t* depth) {
    if (!depth) return MOTCHI_RT_E_NULL_ARGUMENT;
    if (*depth != 0u) return MOTCHI_RT_E_REENTRANT;
    *depth = 1u;
    return MOTCHI_RT_OK;
}

static inline void motchi_rt_dispatch_leave(uint32_t* depth) {
    if (depth) *depth = 0u;
}

/* May a native module image be unloaded? Only after destroy returned for every instance it created. A
   quarantined (quiescence timeout) or still-stopping instance keeps the image loaded forever. */
static inline int motchi_rt_unload_permitted(uint32_t live_instances, uint32_t quarantined_instances) {
    return live_instances == 0u && quarantined_instances == 0u;
}

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* MOTCHI_RUNTIME_V1_REFERENCE_H */
