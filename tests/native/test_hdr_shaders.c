// Compile the shipped HDR replacement with the same variant defines as combine_hdr_lut.
// Minimal guest declarations keep this independent of game files and GPU availability.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <shaderc/shaderc.h>
#include "../../runtime/nvn/vulkan/bloom_prefilter.h"

static const char grade[] =
#include "hdr_lut.inc"
;

static void check(shaderc_compiler_t compiler, const char *name, const char *src) {
    shaderc_compilation_result_t result = shaderc_compile_into_spv(
        compiler, src, strlen(src), shaderc_fragment_shader, name, "main", NULL);
    assert(result);
    if (shaderc_result_get_compilation_status(result) != shaderc_compilation_status_success)
        fprintf(stderr, "%s: %s\n", name, shaderc_result_get_error_message(result));
    assert(shaderc_result_get_compilation_status(result) == shaderc_compilation_status_success);
    shaderc_result_release(result);
}

int main(void) {
    static const char guest[] =
        "#version 460\n"
        "layout(location=0) in vec4 v0; layout(location=0) out vec4 c0;\n"
        "layout(set=1,binding=1) uniform C1 { uvec4 cb1[1]; };\n"
        "layout(set=1,binding=3) uniform C3 { uvec4 cb3[4]; };\n"
        "layout(set=1,binding=32) uniform sampler2D t0;\n"
        "layout(set=1,binding=33) uniform sampler2D t1;\n"
        "layout(set=1,binding=34) uniform sampler2D t2;\n"
        "layout(set=1,binding=35) uniform sampler3D t3;\n"
        "void monado_sdr_main() { c0=vec4(0); gl_FragDepth=0.0; }\n";
    static const char *variants[] = {
        "layout(set=1,binding=36) uniform sampler3D t4;\n",
        "#define MONADO_HDR_SINGLE_LUT\n",
        "#define MONADO_HDR_SINGLE_LUT\n#define MONADO_HDR_TITLE_TINT\n"
        "layout(set=1,binding=19) uniform Tint { vec4 ltint[2]; };\n",
    };
    const char *body = strstr(grade, "// MONADO_HDR_COMBINED");
    assert(body);
    shaderc_compiler_t compiler = shaderc_compiler_initialize();
    assert(compiler);
    for (size_t i = 0; i < sizeof variants / sizeof variants[0]; ++i) {
        char src[sizeof grade + sizeof guest + 256];
        int n = snprintf(src, sizeof src, "%s%s%s", guest, variants[i], body);
        assert(n > 0 && (size_t)n < sizeof src);
        check(compiler, "grade.frag", src);
    }
    check(compiler, "bloom.frag", monado_bloom_prefilter_capped_glsl);
    check(compiler, "bloom_karis.frag", monado_bloom_prefilter_karis_glsl);
    check(compiler, "bloom_box.frag", monado_bloom_prefilter_box_glsl);
    shaderc_compiler_release(compiler);
    puts("HDR grade and bloom variants compiled");
    return 0;
}
