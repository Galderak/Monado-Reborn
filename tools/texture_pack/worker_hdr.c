#define BCDEC_IMPLEMENTATION
#include <bcdec.h>
#include <stddef.h>

void bc6_decode(const unsigned char *src, size_t width, size_t height, unsigned short *rgb) {
    for (size_t y = 0; y < height; y += 4)
        for (size_t x = 0; x < width; x += 4, src += 16)
            bcdec_bc6h_half(src, rgb + (y * width + x) * 3, (int)width * 3, 0);
}
