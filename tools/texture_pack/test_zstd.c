// Linux worker integration test. Build with -ldl -pthread.
#include "../../runtime/nvn/vulkan/tex_override_zstd.h"
#include <assert.h>
#include <string.h>

int main(void) {
    // One Zstandard frame containing 128 zero bytes and a trailing test byte.
    const uint8_t frame[] = {40,181,47,253,32,128,69,0,0,16,0,0,1,0,59,5,88,0};
    const uint8_t zeros[128] = {0};
    size_t n = 0;
    uint8_t *out = tex_zstd_decode(frame, sizeof frame - 1, &n);
    assert(out && n == sizeof zeros && !memcmp(out, zeros, n));
    free(out);
    assert(!tex_zstd_decode(frame, sizeof frame, &n));
    for (size_t i = 0; i < sizeof frame - 1; ++i)
        assert(!tex_zstd_decode(frame, i, &n));
    return 0;
}
