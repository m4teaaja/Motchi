// Startup contract headers compiled as C++20.
#include "motchi/startup_pipe_v1.h"
#include "motchi/startup_v1.h"

#if defined(__cplusplus)
#define HDR_ASSERT(c, m) static_assert(c, m)
#else
#define HDR_ASSERT(c, m) _Static_assert(c, m)
#endif

HDR_ASSERT(MOTCHI_SP_MAX_FRAME == MOTCHI_SP_HEADER_SIZE + MOTCHI_SP_MAX_PAYLOAD, "frame bound");
HDR_ASSERT(MOTCHI_SP_MAX_PAYLOAD == MOTCHI_SP_PAYLOAD_SIGN_IN_MAX, "largest payload is SIGN_IN");
HDR_ASSERT(MOTCHI_SP_PAYLOAD_SIGN_IN_MAX ==
               1 + MOTCHI_STARTUP_MAX_USERNAME_BYTES + 2 + MOTCHI_STARTUP_MAX_PASSWORD_BYTES,
           "SIGN_IN bound");
HDR_ASSERT(MOTCHI_SP_PAYLOAD_ENTITLEMENTS_MAX == 1 + MOTCHI_STARTUP_MAX_CHANNELS, "ENTITLEMENTS bound");
HDR_ASSERT(MOTCHI_SP_PAYLOAD_ARTIFACT_READY ==
               4 + 4 + 8 + MOTCHI_STARTUP_SHA256_BYTES + MOTCHI_STARTUP_NONCE_BYTES + 4 + 4,
           "ARTIFACT_READY layout");
HDR_ASSERT(MOTCHI_SP_PAYLOAD_ERROR == 2 + 1 + 1 + 4 + MOTCHI_STARTUP_CORRELATION_ID_BYTES, "ERROR layout");
HDR_ASSERT(MOTCHI_SP_OFFSET_PAYLOAD_LENGTH + 4 == MOTCHI_SP_HEADER_SIZE, "header layout");
HDR_ASSERT(MOTCHI_STARTUP_MAX_ARTIFACT_BYTES == 128 * 1024 * 1024, "artifact bound");
#include <cstdio>

int main() {
    std::printf("startup headers (C++20): PASS\n");
    return 0;
}
