#pragma once
#ifdef _WIN32
#include <zstd.h>
#else
#include <dlfcn.h>
#include <pthread.h>
#endif
#include <stdint.h>
#include <stdlib.h>

static struct {
    unsigned long long (*content_size)(const void *, size_t);
    size_t (*frame_size)(const void *, size_t);
    size_t (*decompress)(void *, size_t, const void *, size_t);
} tex_zstd
#ifdef _WIN32
    = {ZSTD_getFrameContentSize, ZSTD_findFrameCompressedSize, ZSTD_decompress};
#else
    ;

static void tex_zstd_init(void) {
    void *lib = dlopen("libzstd.so.1", RTLD_LOCAL | RTLD_NOW);
    if (!lib) return;
    tex_zstd.content_size = dlsym(lib, "ZSTD_getFrameContentSize");
    tex_zstd.frame_size = dlsym(lib, "ZSTD_findFrameCompressedSize");
    tex_zstd.decompress = dlsym(lib, "ZSTD_decompress");
}

#endif
// Exactly one frame, a declared size within the existing DDS limit and no trailing data.
static uint8_t *tex_zstd_decode(const void *src, size_t len, size_t *written) {
#ifndef _WIN32
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, tex_zstd_init);
    if (!tex_zstd.content_size || !tex_zstd.frame_size || !tex_zstd.decompress) return NULL;
#endif
    unsigned long long n = tex_zstd.content_size(src, len);
    if (n < 128 || n > (256u << 20) || tex_zstd.frame_size(src, len) != len) return NULL;
    uint8_t *out = malloc((size_t)n);
    if (!out) return NULL;
    if (tex_zstd.decompress(out, (size_t)n, src, len) != n) {
        free(out);
        return NULL;
    }
    *written = (size_t)n;
    return out;
}
