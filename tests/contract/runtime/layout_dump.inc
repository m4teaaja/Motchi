/*
 * Prints the Runtime V1 layout and constant tables in the canonical golden format and compares them with
 * contracts/runtime/fixtures/{layout,status}-v1.0.txt. Included by a C11 and a C++20 translation unit so
 * both language bindings are checked against the same golden bytes. Test-only.
 */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "motchi/runtime_v1.h"

#if defined(__cplusplus)
#define MOTCHI_ALIGNOF(T) alignof(T)
#else
#define MOTCHI_ALIGNOF(T) _Alignof(T)
#endif

#define MOTCHI_DUMP_CAPACITY 32768

typedef struct dump_buffer {
    char text[MOTCHI_DUMP_CAPACITY];
    size_t used;
    int overflow;
} dump_buffer;

static void dump_line(dump_buffer* b, const char* a, const char* c, unsigned long long v1, unsigned long long v2, int kind) {
    int n;
    if (b->overflow) return;
    if (kind == 0)
        n = snprintf(b->text + b->used, MOTCHI_DUMP_CAPACITY - b->used, "struct %s size=%llu align=%llu\n", a, v1, v2);
    else if (kind == 1)
        n = snprintf(b->text + b->used, MOTCHI_DUMP_CAPACITY - b->used, "  %s offset=%llu size=%llu\n", a, v1, v2);
    else
        n = snprintf(b->text + b->used, MOTCHI_DUMP_CAPACITY - b->used, "%s %s %llu\n", a, c, v1);
    if (n < 0 || (size_t)n >= MOTCHI_DUMP_CAPACITY - b->used) {
        b->overflow = 1;
        return;
    }
    b->used += (size_t)n;
}

#define DUMP_STRUCT(b, T) dump_line(b, #T, "", (unsigned long long)sizeof(T), (unsigned long long)MOTCHI_ALIGNOF(T), 0)
#define DUMP_FIELD(b, T, f) \
    dump_line(b, #f, "", (unsigned long long)offsetof(T, f), (unsigned long long)sizeof(((T*)0)->f), 1)
#define DUMP_STATUS(b, s) dump_line(b, "status", #s, (unsigned long long)(s), 0, 2)
#define DUMP_CONST(b, c) dump_line(b, "const", #c, (unsigned long long)(c), 0, 2)

static void dump_layout(dump_buffer* b) {
    DUMP_STRUCT(b, motchi_rt_utf8);
    DUMP_FIELD(b, motchi_rt_utf8, data);
    DUMP_FIELD(b, motchi_rt_utf8, size);
    DUMP_FIELD(b, motchi_rt_utf8, reserved0);
    DUMP_STRUCT(b, motchi_rt_table_header);
    DUMP_FIELD(b, motchi_rt_table_header, struct_size);
    DUMP_FIELD(b, motchi_rt_table_header, abi_major);
    DUMP_FIELD(b, motchi_rt_table_header, abi_minor);
    DUMP_FIELD(b, motchi_rt_table_header, capabilities);
    DUMP_FIELD(b, motchi_rt_table_header, required_capabilities);
    DUMP_FIELD(b, motchi_rt_table_header, reserved0);
    DUMP_STRUCT(b, motchi_rt_diagnostic);
    DUMP_FIELD(b, motchi_rt_diagnostic, struct_size);
    DUMP_FIELD(b, motchi_rt_diagnostic, severity);
    DUMP_FIELD(b, motchi_rt_diagnostic, stage);
    DUMP_FIELD(b, motchi_rt_diagnostic, code);
    DUMP_FIELD(b, motchi_rt_diagnostic, instance_generation);
    DUMP_FIELD(b, motchi_rt_diagnostic, context);
    DUMP_STRUCT(b, motchi_rt_host_v1);
    DUMP_FIELD(b, motchi_rt_host_v1, header);
    DUMP_FIELD(b, motchi_rt_host_v1, context);
    DUMP_FIELD(b, motchi_rt_host_v1, diagnostic);
    DUMP_FIELD(b, motchi_rt_host_v1, readiness);
    DUMP_FIELD(b, motchi_rt_host_v1, capture_intent);
    DUMP_FIELD(b, motchi_rt_host_v1, stop_progress);
    DUMP_STRUCT(b, motchi_rt_query_info);
    DUMP_FIELD(b, motchi_rt_query_info, struct_size);
    DUMP_FIELD(b, motchi_rt_query_info, profile_id);
    DUMP_FIELD(b, motchi_rt_query_info, platform_id);
    DUMP_FIELD(b, motchi_rt_query_info, reserved0);
    DUMP_FIELD(b, motchi_rt_query_info, host);
    DUMP_STRUCT(b, motchi_rt_query_result);
    DUMP_FIELD(b, motchi_rt_query_result, struct_size);
    DUMP_FIELD(b, motchi_rt_query_result, abi_major);
    DUMP_FIELD(b, motchi_rt_query_result, abi_minor);
    DUMP_FIELD(b, motchi_rt_query_result, host_capabilities);
    DUMP_FIELD(b, motchi_rt_query_result, runtime_capabilities);
    DUMP_FIELD(b, motchi_rt_query_result, reserved0);
    DUMP_STRUCT(b, motchi_rt_create_info);
    DUMP_FIELD(b, motchi_rt_create_info, struct_size);
    DUMP_FIELD(b, motchi_rt_create_info, profile_id);
    DUMP_FIELD(b, motchi_rt_create_info, platform_id);
    DUMP_FIELD(b, motchi_rt_create_info, reserved0);
    DUMP_FIELD(b, motchi_rt_create_info, host);
    DUMP_FIELD(b, motchi_rt_create_info, surface_handle);
    DUMP_FIELD(b, motchi_rt_create_info, data_root);
    DUMP_FIELD(b, motchi_rt_create_info, options);
    DUMP_STRUCT(b, motchi_rt_init_info);
    DUMP_FIELD(b, motchi_rt_init_info, struct_size);
    DUMP_FIELD(b, motchi_rt_init_info, readiness_timeout_ms);
    DUMP_FIELD(b, motchi_rt_init_info, instance_generation);
    DUMP_STRUCT(b, motchi_rt_surface_info);
    DUMP_FIELD(b, motchi_rt_surface_info, struct_size);
    DUMP_FIELD(b, motchi_rt_surface_info, flags);
    DUMP_FIELD(b, motchi_rt_surface_info, surface_handle);
    DUMP_FIELD(b, motchi_rt_surface_info, generation);
    DUMP_FIELD(b, motchi_rt_surface_info, client_width);
    DUMP_FIELD(b, motchi_rt_surface_info, client_height);
    DUMP_FIELD(b, motchi_rt_surface_info, framebuffer_width);
    DUMP_FIELD(b, motchi_rt_surface_info, framebuffer_height);
    DUMP_FIELD(b, motchi_rt_surface_info, dpi_x);
    DUMP_FIELD(b, motchi_rt_surface_info, dpi_y);
    DUMP_STRUCT(b, motchi_rt_input_event);
    DUMP_FIELD(b, motchi_rt_input_event, kind);
    DUMP_FIELD(b, motchi_rt_input_event, modifiers);
    DUMP_FIELD(b, motchi_rt_input_event, code);
    DUMP_FIELD(b, motchi_rt_input_event, value);
    DUMP_FIELD(b, motchi_rt_input_event, capture_epoch);
    DUMP_FIELD(b, motchi_rt_input_event, x);
    DUMP_FIELD(b, motchi_rt_input_event, y);
    DUMP_FIELD(b, motchi_rt_input_event, timestamp_ns);
    DUMP_STRUCT(b, motchi_rt_input_batch);
    DUMP_FIELD(b, motchi_rt_input_batch, struct_size);
    DUMP_FIELD(b, motchi_rt_input_batch, event_count);
    DUMP_FIELD(b, motchi_rt_input_batch, events);
    DUMP_FIELD(b, motchi_rt_input_batch, dispositions);
    DUMP_FIELD(b, motchi_rt_input_batch, disposition_capacity);
    DUMP_FIELD(b, motchi_rt_input_batch, capture_epoch);
    DUMP_STRUCT(b, motchi_rt_capture_info);
    DUMP_FIELD(b, motchi_rt_capture_info, struct_size);
    DUMP_FIELD(b, motchi_rt_capture_info, capture_epoch);
    DUMP_FIELD(b, motchi_rt_capture_info, state);
    DUMP_FIELD(b, motchi_rt_capture_info, flags);
    DUMP_STRUCT(b, motchi_rt_frame_sample);
    DUMP_FIELD(b, motchi_rt_frame_sample, struct_size);
    DUMP_FIELD(b, motchi_rt_frame_sample, flags);
    DUMP_FIELD(b, motchi_rt_frame_sample, frame_index);
    DUMP_FIELD(b, motchi_rt_frame_sample, timestamp_ns);
    DUMP_FIELD(b, motchi_rt_frame_sample, interval_ns);
    DUMP_STRUCT(b, motchi_rt_stop_status);
    DUMP_FIELD(b, motchi_rt_stop_status, struct_size);
    DUMP_FIELD(b, motchi_rt_stop_status, state);
    DUMP_FIELD(b, motchi_rt_stop_status, result);
    DUMP_FIELD(b, motchi_rt_stop_status, reserved0);
    DUMP_FIELD(b, motchi_rt_stop_status, elapsed_ms);
    DUMP_STRUCT(b, motchi_rt_api_v1);
    DUMP_FIELD(b, motchi_rt_api_v1, header);
    DUMP_FIELD(b, motchi_rt_api_v1, query);
    DUMP_FIELD(b, motchi_rt_api_v1, create);
    DUMP_FIELD(b, motchi_rt_api_v1, initialize);
    DUMP_FIELD(b, motchi_rt_api_v1, surface_changed);
    DUMP_FIELD(b, motchi_rt_api_v1, request_frame);
    DUMP_FIELD(b, motchi_rt_api_v1, input);
    DUMP_FIELD(b, motchi_rt_api_v1, capture_changed);
    DUMP_FIELD(b, motchi_rt_api_v1, frame_sample);
    DUMP_FIELD(b, motchi_rt_api_v1, request_stop);
    DUMP_FIELD(b, motchi_rt_api_v1, poll_stop);
    DUMP_FIELD(b, motchi_rt_api_v1, destroy);
}

static void dump_status(dump_buffer* b) {
    DUMP_CONST(b, MOTCHI_RT_ABI_MAJOR);
    DUMP_CONST(b, MOTCHI_RT_ABI_MINOR);
    DUMP_STATUS(b, MOTCHI_RT_OK);
    DUMP_STATUS(b, MOTCHI_RT_PENDING);
    DUMP_STATUS(b, MOTCHI_RT_DROPPED);
    DUMP_STATUS(b, MOTCHI_RT_E_ABI_MAJOR_UNSUPPORTED);
    DUMP_STATUS(b, MOTCHI_RT_E_STRUCT_SIZE);
    DUMP_STATUS(b, MOTCHI_RT_E_RESERVED_NONZERO);
    DUMP_STATUS(b, MOTCHI_RT_E_MISSING_CAPABILITY);
    DUMP_STATUS(b, MOTCHI_RT_E_PROFILE_UNSUPPORTED);
    DUMP_STATUS(b, MOTCHI_RT_E_PLATFORM_UNSUPPORTED);
    DUMP_STATUS(b, MOTCHI_RT_E_NULL_ARGUMENT);
    DUMP_STATUS(b, MOTCHI_RT_E_INVALID_ARGUMENT);
    DUMP_STATUS(b, MOTCHI_RT_E_BUFFER_TOO_SMALL);
    DUMP_STATUS(b, MOTCHI_RT_E_INVALID_UTF8);
    DUMP_STATUS(b, MOTCHI_RT_E_SPAN_TOO_LONG);
    DUMP_STATUS(b, MOTCHI_RT_E_SURFACE_MISMATCH);
    DUMP_STATUS(b, MOTCHI_RT_E_SURFACE_SIZE_INCONSISTENT);
    DUMP_STATUS(b, MOTCHI_RT_E_WRONG_STATE);
    DUMP_STATUS(b, MOTCHI_RT_E_REENTRANT);
    DUMP_STATUS(b, MOTCHI_RT_E_STALE_GENERATION);
    DUMP_STATUS(b, MOTCHI_RT_E_STOPPING);
    DUMP_STATUS(b, MOTCHI_RT_E_QUIESCENCE_TIMEOUT);
    DUMP_STATUS(b, MOTCHI_RT_E_OUT_OF_MEMORY);
    DUMP_STATUS(b, MOTCHI_RT_E_DEVICE_UNAVAILABLE);
    DUMP_STATUS(b, MOTCHI_RT_E_QUEUE_FULL);
    DUMP_STATUS(b, MOTCHI_RT_E_DEADLINE_EXCEEDED);
    DUMP_STATUS(b, MOTCHI_RT_E_BUSY);
    DUMP_STATUS(b, MOTCHI_RT_E_IO);
    DUMP_STATUS(b, MOTCHI_RT_E_INTERNAL);
    DUMP_CONST(b, MOTCHI_RT_PROFILE_STANDALONE_DEV);
    DUMP_CONST(b, MOTCHI_RT_PLATFORM_WINDOWS_X64);
    DUMP_CONST(b, MOTCHI_RT_HOST_CAPS_KNOWN_V1_0);
    DUMP_CONST(b, MOTCHI_RT_HOST_CAPS_REQUIRED_V1_0);
    DUMP_CONST(b, MOTCHI_RT_RUNTIME_CAPS_KNOWN_V1_0);
    DUMP_CONST(b, MOTCHI_RT_SURFACE_FLAGS_KNOWN_V1_0);
    DUMP_CONST(b, MOTCHI_RT_MODS_KNOWN_V1_0);
    DUMP_CONST(b, MOTCHI_RT_CAPTURE_FLAGS_KNOWN_V1_0);
    DUMP_CONST(b, MOTCHI_RT_SAMPLE_FLAGS_KNOWN_V1_0);
    DUMP_CONST(b, MOTCHI_RT_MAX_STRUCT_SIZE);
    DUMP_CONST(b, MOTCHI_RT_MAX_INPUT_BATCH);
    DUMP_CONST(b, MOTCHI_RT_MAX_DATA_ROOT_BYTES);
    DUMP_CONST(b, MOTCHI_RT_MAX_OPTIONS_BYTES);
    DUMP_CONST(b, MOTCHI_RT_MAX_DIAGNOSTIC_CONTEXT_BYTES);
    DUMP_CONST(b, MOTCHI_RT_MAX_SURFACE_EXTENT);
    DUMP_CONST(b, MOTCHI_RT_SURFACE_SIZE_TOLERANCE_PX);
    DUMP_CONST(b, MOTCHI_RT_MIN_DPI);
    DUMP_CONST(b, MOTCHI_RT_MAX_DPI);
    DUMP_CONST(b, MOTCHI_RT_MAX_READINESS_TIMEOUT_MS);
    DUMP_CONST(b, MOTCHI_RT_STOP_QUIESCENCE_TIMEOUT_MS);
    DUMP_CONST(b, MOTCHI_RT_MAX_FRAME_INTERVAL_NS);
    DUMP_CONST(b, MOTCHI_RT_MAX_MOUSE_BUTTON);
}

/* Reads a golden file, dropping '\r' so a CRLF checkout cannot mask or fake a difference. */
static int read_golden(const char* path, dump_buffer* out) {
    FILE* f = fopen(path, "rb");
    int c;
    memset(out, 0, sizeof *out);
    if (!f) return 0;
    while ((c = fgetc(f)) != EOF) {
        if (c == '\r') continue;
        if (out->used + 1 >= MOTCHI_DUMP_CAPACITY) {
            fclose(f);
            return 0;
        }
        out->text[out->used++] = (char)c;
    }
    fclose(f);
    return 1;
}

/* Golden files may carry leading '#' comment lines; they are not part of the comparison. */
static const char* skip_comments(const char* p) {
    while (*p == '#') {
        while (*p && *p != '\n') ++p;
        if (*p == '\n') ++p;
    }
    return p;
}

static int compare_with_golden(const char* label, const char* golden_path, const dump_buffer* actual) {
    static dump_buffer golden;
    const char* g;
    const char* a = actual->text;
    unsigned line = 1;
    if (actual->overflow) {
        fprintf(stderr, "%s: dump overflow\n", label);
        return 1;
    }
    if (!read_golden(golden_path, &golden)) {
        fprintf(stderr, "%s: cannot read golden %s\n", label, golden_path);
        return 1;
    }
    g = skip_comments(golden.text);
    if (strcmp(g, a) == 0) {
        printf("%s: PASS (%llu bytes match %s)\n", label, (unsigned long long)actual->used, golden_path);
        return 0;
    }
    while (*g && *a && *g == *a) {
        if (*g == '\n') ++line;
        ++g;
        ++a;
    }
    fprintf(stderr, "%s: FAIL, first difference at line %u\n--- actual output ---\n%s", label, line, actual->text);
    return 1;
}

static int run_layout_dump(int argc, char** argv) {
    static dump_buffer layout, status;
    int failures = 0;
    if (argc != 3) {
        fprintf(stderr, "usage: %s <layout-golden> <status-golden>\n", argv[0]);
        return 2;
    }
    dump_layout(&layout);
    dump_status(&status);
    failures += compare_with_golden("layout", argv[1], &layout);
    failures += compare_with_golden("status", argv[2], &status);
    return failures == 0 ? 0 : 1;
}
