// Narrow specializations of the Maxwell fragment translation. Keep the
// shader's descriptor layout and the original shader as the fallback.
#pragma once

// The guest computes two corrected reciprocal quotients and three 32-bit
// products from XMAD halves. Preserve the reciprocal bias, both corrections,
// zero-divisor behavior, and uint wrap before rebasing each guest address.
// The intervening depth and material calculations retain their original order.
static char *native_cluster_src(const char *src) {
    const char *a = strstr(src, "    r38 = as_u(float(r9));");
    const char *b = a ? strstr(a, "    r21 = as_u((as_f(r7) * as_f(r21)));") : NULL;
    if (!b || hmix(1469598103934665603ull, a, b - a) != 0x1ccac85d48f2c6f1ull) return NULL;
    static const char body[] =
        "    uvec2 pixels = uvec2(nclamp(trunc(as_f(r35)), 0.0f, 4294967040.0f),\n"
        "                          nclamp(trunc(as_f(r37)), 0.0f, 4294967040.0f));\n"
        "    uvec2 tile = uvec2(r8, r9);\n"
        "    vec2 recip = uintBitsToFloat(floatBitsToUint(1.0 / vec2(tile)) - 2u);\n"
        "    uvec2 q = uvec2(nclamp(trunc(recip * vec2(pixels)), vec2(0), vec2(4294967040.0)));\n"
        "    q += uvec2(nclamp(trunc(recip * vec2(pixels - tile*q)), vec2(0), vec2(4294967040.0)));\n"
        "    q += uvec2(greaterThanEqual(pixels - tile*q, tile));\n"
        "    q = mix(q, uvec2(0xffffffffu), equal(tile, uvec2(0u)));\n"
        "    r2 = (min(q.x, r0-1u)*r1 + min(r1-1u-q.y, r1-1u))*r2;\n"
        "    r12 = as_u(log2(as_f(r12)));\n"
        "    r7 = as_u(v0[1] * gl_FragCoord.w * as_f(r30));\n"
        "    r10 = as_u(log2(as_f(r10)));\n"
        "    r11 = as_u(log2(as_f(r11)));\n"
        "    r9 = as_u(v0[2] * gl_FragCoord.w * as_f(r30));\n"
        "    r1 = as_u(log2(as_f(r24)));\n"
        "    r4 = as_u(fma(as_f(r1), as_f(cb1[0][1]), as_f(r4)));\n"
        "    r9 = as_u((1.0f / as_f(r9)));\n"
        "    r4 = as_u(fma(as_f(r5), as_f(r4), as_f(cb1[0][2])));\n"
        "    r4 = as_u((true ? fmin(as_f(r6), as_f(r4)) : fmax(as_f(r6), as_f(r4))));\n"
        "    r6 = as_u(v0[0] * gl_FragCoord.w * as_f(r30));\n"
        "    r4 = as_u((false ? fmin(as_f(0u), as_f(r4)) : fmax(as_f(0u), as_f(r4))));\n"
        "    r4 = uint(nclamp(trunc(as_f(r4)), 0.0f, 4294967040.0f));\n"
        "    r2 = (r4 + r2);\n"
        "    r2 = ((0x00000003u) >= 32u ? 0u : (r2 << (0x00000003u)));\n"
        "    uint64_t clusterBase = (uint64_t(cb0[81][1]) << 32 | uint64_t(cb0[81][0])) - 0x7240000000ul;\n"
        "    uint64_t clusterWord = clusterBase + uint64_t(r2);\n"
        "    uint64_t clusterCount = clusterBase + uint64_t(r2+4u);\n"
        "    r35 = clusterCount < 0xd4000000ul ? gmem_.w[uint(clusterCount >> 2)] : 0u;\n"
        "    r8 = clusterWord < 0xd4000000ul ? gmem_.w[uint(clusterWord >> 2)] : 0u;\n"
        "    r4 = as_u((as_f(r18) + (-as_f(r19))));\n"
        "    r21 = as_u(((-as_f(r20)) + as_f(r21)));\n"
        "    r1 = 0x39cd9a67u;\n"
        "    r4 = as_u(fma(as_f(r34), as_f(r4), as_f(r19)));\n"
        "    r21 = as_u(fma(as_f(r21), as_f(r34), as_f(r20)));\n"
        "    r16 = as_u((as_f(r16) + as_f(0xbf000000u)));\n"
        "    r0 = as_u(fma(as_f(r36), as_f(0x437f0000u), as_f(r1)));\n"
        "    r0 = uint(nclamp(trunc(as_f(r0)), 0.0f, 4294967040.0f));\n"
        "    r18 = as_u(((-as_f(r4)) + as_f(r21)));\n"
        "    r21 = as_u((as_f(r24) * (-as_f(r9))));\n"
        "    r17 = as_u((as_f(r17) + as_f(0xbf000000u)));\n"
        "    r29 = as_u((as_f(r16) * as_f(0x40000000u)));\n"
        "    r20 = as_u((as_f(r6) * as_f(r21)));\n"
        "    r30 = as_u((as_f(r17) * as_f(0x40000000u)));\n"
        "    r1 = as_u((as_f(r29) * as_f(r29)));\n";
    size_t prefix = a - src, suffix = strlen(b);
    char *result = malloc(prefix + sizeof body + suffix);
    if (!result) return NULL;
    memcpy(result, src, prefix);
    memcpy(result + prefix, body, sizeof body - 1);
    memcpy(result + prefix + sizeof body - 1, b, suffix + 1);
    return result;
}

// Only replace the two known light loops. The point count is the low
// half of the cluster count, followed by the spot count in the high half.
// Each group processes one wave-uniform list in guest order. The first
// byte can be unaligned. Refresh on a word boundary or 32-bit offset wrap.
static char *replace_light_loops_ex(const char *src, const char *start, const char *end, bool backface_reject) {
    static const char setup[] =
        "  {\n"
        "    vec3 sumRGB = uintBitsToFloat(uvec3(r17,r16,r19));\n"
        "    vec3 N = uintBitsToFloat(uvec3(r29,r30,r31));\n"
        "    vec3 V = uintBitsToFloat(uvec3(r15,r23,r10));\n"
        "    vec3 pos = vec3(as_f(r20),as_f(r21),-as_f(r24));\n"
        "    vec3 F0 = uintBitsToFloat(uvec3(r36,r37,r40));\n"
        "    vec3 baseRGB = uintBitsToFloat(uvec3(r33,r34,r22)) * as_f(0x3ea2f983u);\n"
        "    vec3 diffuse = fma(F0,-baseRGB,baseRGB);\n"
        "    uint64_t listBase = (uint64_t(cb0[83][1]) << 32 | uint64_t(cb0[83][0])) - 0x7240000000ul;\n";
    // Emit two constant-specialized loops. Keep explicit vector factors
    // in the BRDF. Scalar-vector reassociation changed output bits on RADV.
    static const char loop[] =
        "    if (%s != 0u) {\n"
        "      for (uint group = 0u; group < 128u; group++) {\n"
        "        uint first = subgroupBroadcastFirst(%s);\n"
        "        uint count = subgroupBroadcastFirst(%s);\n"
        "        if (first != %s || count != %s) continue;\n"
        "        uint word = 0u;\n"
        "        for (uint i = 0u; i < count; i++) {\n"
        "          uint64_t addr = listBase + uint64_t(first+i);\n"
        "          if (i == 0u || first+i == 0u || (addr & 3ul) == 0ul)\n"
        "            word = addr < 0xd4000000ul ? gmem_.w[uint(addr >> 2)] : 0u;\n"
        "          uint id = (word >> (uint(addr & 3ul)*8u)) & 255u;\n"
        "          bool spot = %s;\n"
        "          uint j = id * (spot ? 4u : 3u);\n"
        "          vec3 center = uintBitsToFloat(spot ? cb5[j+1u] : cb4[j+1u]).xyz;\n"
        "          vec4 params = uintBitsToFloat(spot ? cb5[j+2u] : cb4[j+2u]);\n"
        "          vec4 cone = spot ? uintBitsToFloat(cb5[j+3u]) : vec4(0);\n"
        "          vec3 delta = center - pos;\n"
        "%s"
        "          float d2 = fma(delta.z,delta.z,fma(delta.y,delta.y,delta.x*delta.x));\n"
        "          float strength = exp2(params.w * log2(1.0 - saturate((spot ? cone.w : params.x) * sqrt(d2))));\n"
        "          if (!(strength > 0.0)) continue;\n"
        "          vec3 L = delta * inversesqrt(d2);\n"
        "          if (spot) {\n"
        "            float t = saturate(params.y * (fma(L.z,cone.z,fma(L.y,cone.y,L.x*cone.x)) - params.x));\n"
        "            float angular = t*t;\n"
        "            if (as_u(angular) == 0u) continue;\n"
        "            strength *= angular;\n"
        "          }\n"
        "          float nl = saturate(fma(N.z,L.z,fma(N.y,L.y,N.x*L.x)));\n"
        "          vec3 H = V + L;\n"
        "          H *= inversesqrt(fma(H.z,H.z,fma(H.y,H.y,H.x*H.x)));\n"
        "          float grazing = log2(saturate(fma(V.z,-L.z,fma(V.y,-L.y,V.x*-L.x))));\n"
        "          float nh = saturate(fma(N.z,H.z,fma(N.y,H.y,N.x*H.x)) * (1.0 - exp2(grazing * as_f(cb3[14][3]))));\n"
        "          float lh = saturate(fma(L.z,H.z,fma(L.y,H.y,L.x*H.x)));\n"
        "          float rough = saturate(as_f(r28) + params.z);\n"
        "          float a2 = rough * rough;\n"
        "          float a4 = a2 * a2;\n"
        "          float denom = fma(nh,fma(nh,a4,-nh),as_f(cb1[0][2]));\n"
        "          float vis = fma(lh,a2 + fma(a2,-lh,lh),as_f(cb1[1][1]));\n"
        "          float scale = a4 * (1.0 / (denom * denom)) * (1.0 / vis) * 0.25;\n"
        "          float f = exp2(log2(1.0 - lh) * 5.0);\n"
        "          vec3 fresnel = F0 + fma(F0,vec3(-f),vec3(f));\n"
        "          vec3 spec = (1.0 - exp2(grazing * as_f(cb3[13][3]))) * fresnel * scale;\n"
        "          vec3 brdf = fma(vec3(as_f(r14)),diffuse,vec3(as_f(r38)) * spec * vec3(as_f(0x3ea2f983u)));\n"
        "          vec3 color = uintBitsToFloat(spot ? cb5[j] : cb4[j]).xyz;\n"
        "          sumRGB = fma(vec3(strength),nl * brdf * color,sumRGB);\n"
        "        }\n"
        "        break;\n"
        "      }\n"
        "    }\n";
    static const char finish[] =
        "    r17 = as_u(sumRGB.r);\n"
        "    r16 = as_u(sumRGB.g);\n"
        "    r19 = as_u(sumRGB.b);\n"
        "  }\n";
    // Both formatted loops are shorter than the translated guest loops
    // together. Refuse truncation if that changes.
    size_t prefix = start - src, space = end - start;
    char *result = malloc(strlen(src) + 1);
    if (!result) return NULL;
    memcpy(result, src, prefix);
    char *out = result + prefix;
    if (space < sizeof setup + sizeof finish) goto fail;
    memcpy(out, setup, sizeof setup - 1);
    out += sizeof setup - 1;
    space -= sizeof setup - 1;
    static const char bf_reject[] =
        "          float nd = fma(N.z,delta.z,fma(N.y,delta.y,N.x*delta.x));\n"
        "          if (!(nd > -1e-5)) continue;\n";
    for (unsigned spot = 0; spot < 2; ++spot) {
        const char *count = spot ? "r35" : "r41";
        const char *first = spot ? "r8+r41" : "r8";
        int n = snprintf(out, space, loop, count, first, count, first, count,
                         spot ? "true" : "false", backface_reject ? bf_reject : "");
        if (n < 0 || (size_t)n >= space) goto fail;
        out += n;
        space -= n;
    }
    if (space < sizeof finish - 1) goto fail;
    memcpy(out, finish, sizeof finish - 1);
    strcpy(out + sizeof finish - 1, end);
    return result;
fail:
    free(result);
    return NULL;
}

static char *replace_light_loops(const char *src, const char *start, const char *end) {
    return replace_light_loops_ex(src, start, end, false);
}

static char *native_light_src_ex(const char *src, bool backface_reject) {
    static const char marker[] = "    r38 = as_u(saturate((as_f(r38) + as_f(0xbf800000u))));\n";
    const char *start = strstr(src, marker);
    if (!start) return NULL;
    start += sizeof marker - 1;
    const char *end = strstr(start, "    { vec4 t = texture(t8, vec2(as_f(r39), as_f(r28)));");
    if (!end || hmix(1469598103934665603ull, start, end - start) != 0xd32540db91e46d3ull) return NULL;

    return replace_light_loops_ex(src, start, end, backface_reject);
}

static char *native_light_src(const char *src) {
    return native_light_src_ex(src, false);
}

// Each group shares one sampler, never an image. The last four inputs
// of the two feedback materials have different filtering from the others.
static unsigned sampler_split(uint64_t hash, unsigned count) {
    switch (hash) {
    case 0x40387bf6ab109d48ull: return count == 10 ? count : 0;
    case 0x6e4c3ff7d830c3daull: return count == 15 ? count : 0;
    case 0xa0705298ac9b78bdull: return count == 17 ? count : 0;
    case 0xf934ec04bdfac73full: return count == 16 ? 12 : 0;
    case 0x8221617e3267badeull: return count == 25 ? 21 : 0;
    default: return 0;
    }
}

static bool samplers_match(const VkDescriptorImageInfo *inputs, unsigned count, unsigned split) {
    if (!split || split > count) return false;
    for (unsigned i = 0; i < count; i++)
        if (!inputs[i].sampler || inputs[i].sampler != inputs[i < split ? 0 : split].sampler) return false;
    return true;
}

// Vulkan permits separate image and sampler declarations at a combined
// descriptor binding. Reflect the original module so each binding stays
// combined and no shader-specific descriptor updates are needed.
static char *shared_sampler_src(const char *src, unsigned count, unsigned split) {
    if (!split || split > count || count > 25) return NULL;
    size_t cap = strlen(src) + 1 + 192 * count;
    char *out = malloc(cap);
    if (!out) return NULL;
    size_t len = 0;
    for (unsigned i = 0; i < count; i++) {
        char decl[96];
        snprintf(decl, sizeof decl, "layout(set = 1, binding = %u) uniform sampler2D t%u;\n", 32 + i, i);
        const char *at = strstr(src, decl);
        if (!at) { free(out); return NULL; }
        memcpy(out + len, src, at - src);
        len += at - src;
        src = at + strlen(decl);
        unsigned group = i < split ? 0 : split;
        if (group == i)
            len += snprintf(out + len, cap - len, "layout(set = 1, binding = %u) uniform sampler sharedS%u;\n", 32 + i, i);
        len += snprintf(out + len, cap - len,
            "layout(set = 1, binding = %u) uniform texture2D tex%u;\n#define t%u sampler2D(tex%u, sharedS%u)\n",
            32 + i, i, i, i, group);
    }
    strcpy(out + len, src);
    return out;
}
