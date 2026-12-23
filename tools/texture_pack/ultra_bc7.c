// Reconstruct just the intermediate character mip used by the fitted blend.
#include <stdint.h>
#include <string.h>
#include "bc7enc.h"

#ifdef _WIN32
__declspec(dllexport)
#endif
void ultra_blocks(const uint8_t *rgba, int width, int height, uint8_t *output) {
    bc7enc_compress_block_params params;
    bc7enc_compress_block_init();
    bc7enc_compress_block_params_init(&params);
    params.m_uber_level = 1;
    for (int y = 0; y < height; y += 4) {
        for (int x = 0; x < width; x += 4) {
            uint8_t block[64];
            for (int row = 0; row < 4; ++row)
                memcpy(block + row * 16, rgba + 4 * ((y + row) * width + x), 16);
            bc7enc_compress_block(output, block, &params);
            output += 16;
        }
    }
}
