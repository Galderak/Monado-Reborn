#version 460
// MONADO_HDR_COMBINED
// PsychoV35 / scene mapper adapted from RenoDX (https://github.com/clshortfuse/renodx @ 59bd6f6),
// Copyright (C) 2026 Carlos Lopez, MIT license; via NX2navi. See NOTICE.md (HDR tone mapping).

// The runtime appends this HDR entry point to the translated SDR LUT shader.
layout(std140, set = 1, binding = 21) uniform HDRSettings {
    vec4 hdr;
    vec4 hdr_grade; // hue correction, saturation, gamma, portrait
    vec4 hdr_menu;
    vec4 hdr_reference; // SDR blowout, LUT strength, scene gamma mode, OKLab saturation
    vec4 hdr_light;     // exposure, highlights, shadows, contrast
    vec4 hdr_color;     // highlight saturation, glare compensation, reserved
};

float cf(uvec4 v, int i) { return uintBitsToFloat(v[i]); }

float neutwo(float x, float peak) {
    return peak * x * inversesqrt(x * x + peak * peak);
}

float max_channel_lut_scale(vec3 color) {
    float m = max(max(abs(color.r), abs(color.g)), abs(color.b));
    return inversesqrt(m * m + 1.0);
}

vec3 lut_extended(vec3 color, float scale, float blend) {
    vec3 scaled = max(color * scale, vec3(0.0));
    float gamma = max(cf(cb3[2], 0), 1e-6);
    vec3 encoded = pow(scaled, vec3(gamma));
    vec3 coord = encoded * cf(cb3[3], 2) + cf(cb3[3], 3);
#ifdef MONADO_HDR_SINGLE_LUT
    vec3 lut_c = texture(t3, coord).rgb;
    vec3 graded_encoded = mix(encoded, lut_c, cf(cb3[2], 3) * hdr_reference.y);
#ifdef MONADO_HDR_TITLE_TINT
    if (ltint[0].w > 0.0) {
        float luma = dot(graded_encoded, vec3(0.299, 0.587, 0.114));
        graded_encoded = mix(graded_encoded,
            ltint[0].rgb * pow(luma, ltint[1].w) + ltint[1].rgb * luma, ltint[0].w);
    }
#endif
#else
    // A clamped blend can discard a whole 3D lookup for both grades.
    // Only branch per pixel with explicit LOD. Mipmapped LUTs keep derivatives.
    vec3 lut_c, lut_e;
    if (textureQueryLevels(t3) == 1 && textureQueryLevels(t4) == 1) {
        lut_c = blend == 1.0 ? vec3(0.0) : textureLod(t3, coord, 0.0).rgb;
        lut_e = blend == 0.0 ? vec3(0.0) : textureLod(t4, coord, 0.0).rgb;
    } else {
        lut_c = texture(t3, coord).rgb;
        lut_e = texture(t4, coord).rgb;
    }
    vec3 graded_encoded = mix(encoded, mix(lut_c, lut_e, blend), cf(cb3[2], 3) * hdr_reference.y);
#endif
    vec3 srgb = max(graded_encoded, vec3(0.0));
    vec3 decoded = mix(pow((srgb + 0.055) / 1.055, vec3(2.4)), srgb / 12.92,
                       lessThanEqual(srgb, vec3(0.04045)));
    return decoded / max(scale, 1e-6);
}

// RenoDX ChrominanceOKLab and HueOKLab (bfdb52d), adapted to nonnegative linear LUT outputs.
// Copyright (c) 2025 Carlos Lopez Jr., MIT. See NOTICE.md.
vec3 to_oklab(vec3 rgb) {
    vec3 lms = rgb * mat3(0.4122214708, 0.5363325363, 0.0514459929,
                          0.2119034982, 0.6806995451, 0.1073969566,
                          0.0883024619, 0.2817188376, 0.6299787005);
    return pow(lms, vec3(1.0 / 3.0)) *
        mat3(0.2104542553, 0.7936177850, -0.0040720468,
             1.9779984951, -2.4285922050, 0.4505937099,
             0.0259040371, 0.7827717662, -0.8086757660);
}

vec3 correct_grade(vec3 color, vec3 reference, float hue, float blowout) {
    vec3 lab = to_oklab(color);
    vec3 target = to_oklab(reference);
    float saturation = hdr_reference.w > 0.0 ? hdr_grade.y : 1.0;
    // Use pre-curve scene brightness to fade in highlight saturation.
    // Share the hue pass's OKLab conversion even with both controls active.
    if (hdr_color.x != 1.0) {
        float y = dot(color, vec3(0.2126, 0.7152, 0.0722)) * hdr_light.x;
        float falloff = pow(max(1.0 - 0.01 * y, 0.0), 100.0 * abs(hdr_color.x - 1.0));
        saturation *= hdr_color.x < 1.0 ? falloff : 2.0 - falloff;
    }
    // Match the SDR chroma first. A clipped white reference still contributes
    // to blowout even though it has no usable hue. Share both OKLab conversions.
    float source2 = dot(lab.yz, lab.yz);
    float target2 = dot(target.yz, target.yz);
    if (source2 <= 1e-12) return color;
    if (blowout > 0.0)
        lab.yz *= mix(1.0, sqrt(target2 / source2), blowout);
    if (hue > 0.0 && target2 > 1e-12) {
        vec2 ab = mix(lab.yz, target.yz, hue);
        float magnitude2 = dot(ab, ab);
        if (magnitude2 > 1e-12)
            lab.yz = ab * sqrt(dot(lab.yz, lab.yz) / magnitude2);
    } else if (blowout == 0.0 && saturation == 1.0) {
        return color;
    }
    lab.yz *= saturation;
    vec3 lms = lab * mat3(1.0, 0.3963377774, 0.2158037573,
                          1.0, -0.1055613458, -0.0638541728,
                          1.0, -0.0894841775, -1.2914855480);
    const mat3 lms_to_rgb =
        mat3(4.0767416621, -3.3077115913, 0.2309699292,
             -1.2684380046, 2.6097574011, -0.3413193965,
             -0.0041960863, -0.7034186147, 1.7076147010);
    vec3 linear = lms * lms * lms;
    if (hue == 0.0 && saturation == 1.0) return linear * lms_to_rgb;
    const mat3 rgb_to_ap1 = mat3(0.6130974024, 0.3395231462, 0.0473794514,
                          0.0701937225, 0.9163538791, 0.0134523985,
                          0.0206155929, 0.1095697729, 0.8698146342);
    vec3 ap1 = linear * (lms_to_rgb * rgb_to_ap1);
    return max(ap1, vec3(0.0)) * mat3(1.7050509927, -0.6217921207, -0.0832588720,
                                     -0.1302564175, 1.1408047366, -0.0105483191,
                                     -0.0240033568, -0.1289689761, 1.1529723329);
}

// Adapted from RenoDX ApplyUserColorGrading. Keep the 18% pivot fixed.
// Only run the luminance curve when a non-neutral setting needs it.
vec3 grade_light(vec3 color) {
    color *= hdr_light.x;
    if (all(equal(hdr_light.yzw, vec3(1.0))) && hdr_color.y == 0.0) return color;
    float y = max(dot(color, vec3(0.2126, 0.7152, 0.0722)) / 0.18, 1e-12);
    float adjusted = pow(y, hdr_light.w * (1.0 + hdr_color.y / y));
    adjusted = mix(adjusted, pow(adjusted, hdr_light.y), min(adjusted, 1.0));
    // Bound the unused shadow power above gray. Otherwise a large highlight
    // can cancel to zero in the GPU's fused interpolation at full weight.
    float shadow = min(adjusted, 1.0);
    adjusted = mix(pow(shadow, 2.0 - hdr_light.z), adjusted, shadow);
    return color * (adjusted / y);
}

// Convert sRGB-decoded linear values to the selected display EOTF. The
// inverse transform on the peak keeps the configured peak in display nits.
vec3 display_gamma(vec3 color, float exponent) {
    color = max(color, vec3(0.0));
    vec3 encoded = mix(1.055 * pow(color, vec3(1.0 / 2.4)) - 0.055,
                       color * 12.92, lessThanEqual(color, vec3(0.0031308)));
    return pow(max(encoded, vec3(0.0)), vec3(exponent));
}

vec3 pq(vec3 nits) {
    const float m1 = 0.1593017578125;
    const float m2 = 78.84375;
    const float c1 = 0.8359375;
    const float c2 = 18.8515625;
    const float c3 = 18.6875;
    vec3 p = pow(clamp(nits / 10000.0, 0.0, 1.0), vec3(m1));
    return pow((c1 + c2 * p) / (1.0 + c3 * p), vec3(m2));
}

// PsychoV35 GLSL adapted from NX2navi.
// Copyright (c) 2025 Carlos Lopez Jr.
// Copyright (C) 2026 Carlos Lopez
// SPDX-License-Identifier: MIT
//
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
// documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
// rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
// persons to whom the Software is furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
// Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
// WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
// COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR

const mat3 PSY_BT709_TO_LMS = mat3(0.2896057766, 0.6972466442, 0.0763712786,
                                   0.0901837576, 0.7073490257, 0.1122031464,
                                   0.0155287401, 0.0536093073, 0.5097978305);
const mat3 PSY_LMS_TO_BT709 = mat3(4.9676196505, -4.9223795294, 0.3391991812,
                                   -0.6196828788, 2.0517506515, -0.3587439844,
                                   -0.0861520040, -0.0658193830, 1.9889544833);
const vec3 PSY_D65_WHITE_LMS = vec3(1.0632236993, 0.9097359297, 0.5789358779);   // PSY_BT709_TO_LMS of white

// Exact mean on equal-component vectors.
float psy_mean(vec3 v) { return v.x + ((v.y - v.x) + (v.z - v.x)) / 3.0; }

const mat3 BT709_TO_BT2020 = mat3(
        0.6274040, 0.0690970, 0.0163916,
        0.3292820, 0.9195400, 0.0880132,
        0.0433136, 0.0113612, 0.8955950);

// Fit to the output gamut directly. Fitting to Rec.709 first discards chroma
// in bright colors even when the HDR10 container has room for it.
// Nonnegative linear Rec.709 in, linear BT.2020 relative to paper white out.
vec3 psycho35(vec3 bt709, float peak, float anchor_out_gray) {
    // Fold white normalization into the constant matrix columns.
    const vec3 norm = 1.0 / (0.18 * PSY_D65_WHITE_LMS);
    vec3 source = bt709 * mat3(PSY_BT709_TO_LMS[0] * norm.x,
                                PSY_BT709_TO_LMS[1] * norm.y,
                                PSY_BT709_TO_LMS[2] * norm.z);
    float anchor = anchor_out_gray / peak;
    // Positive LMS and the bounded LUT expansion allow a direct sigmoid.
    // Keep the deficit separately for precision near peak.
    vec3 odds = (anchor / (1.0 - anchor)) * pow(source, vec3(1.0 / (1.0 - anchor)));
    vec3 deficit = 1.0 / (1.0 + odds);
    vec3 response = odds * deficit;
    float mean = psy_mean(response);
    float headroom = psy_mean(deficit);
    vec3 residual = mean > 0.5 ? headroom - deficit : response - mean;

    // Bisect the two chroma directions, retaining the response radius.
    // Floors also make black and neutral inputs safe without divergent branches.
    source -= psy_mean(source);
    float radius2 = dot(residual, residual);
    vec3 midpoint = residual + source * sqrt(radius2 / max(dot(source, source), 1e-30));
    vec3 chroma = midpoint * sqrt(radius2 / max(dot(midpoint, midpoint), 1e-30));
    mat3 to2020 = BT709_TO_BT2020 * transpose(PSY_LMS_TO_BT709);
    vec3 delta = mat3(to2020[0] * PSY_D65_WHITE_LMS.x, to2020[1] * PSY_D65_WHITE_LMS.y,
                      to2020[2] * PSY_D65_WHITE_LMS.z) * chroma;
    float upper = max(delta.r, max(delta.g, delta.b));
    float lower = -min(delta.r, min(delta.g, delta.b));
    float fit = min(1.0, min(headroom / max(upper, 1e-30), mean / max(lower, 1e-30)));
    return peak * (mean + delta * fit);
}

void main() {
    if (hdr.w < 0.0) {
        monado_sdr_main();
        return;
    }
    vec2 uv = v0.xy;
    vec3 scene = texture(t1, uv).rgb;
    float exposure = 1.0 / max(texture(t0, vec2(0.0)).r, 1e-6);
    vec3 exposed = max(scene * exposure, vec3(0.0));
    vec3 aux = texture(t2, uv).rgb;
#ifdef MONADO_HDR_SINGLE_LUT
    float blend = 0.0;
    float depth_seed = fma(aux.z, cf(cb1[0], 0), -aux.y * 63.75 - aux.x * 0.25);
#else
    // Guest r13 drives both LUT interpolation and fragment depth (r4 = -2*r13).
    float blend_seed = fma(aux.z, cf(cb1[0], 0), fma(aux.y, 31.875, aux.x * 0.125));
    float blend = clamp((blend_seed - cf(cb3[1], 0)) * cf(cb3[1], 1), 0.0, 1.0);
    blend = pow(blend, max(cf(cb3[1], 2), 0.0)) * cf(cb3[1], 3);

    float depth_seed = -2.0 * blend_seed;
#endif
    gl_FragDepth = fma(depth_seed, cf(cb3[2], 1), cf(cb3[2], 2)) * (1.0 / -depth_seed);

    float scale = max_channel_lut_scale(exposed);
    vec3 extended = lut_extended(exposed, scale, blend);
    bool needs_reference = hdr_grade.x > 0.0 || hdr_reference.x > 0.0;
    bool perceptual = hdr_reference.w > 0.0;
    if (needs_reference || (perceptual && hdr_grade.y != 1.0) || hdr_color.x != 1.0) {
        vec3 reference = vec3(0.0);
        if (needs_reference)
            reference = lut_extended(min(exposed, vec3(1.0)), 1.0, blend);
        extended = correct_grade(extended, reference, hdr_grade.x, hdr_reference.x);
    }
    extended = grade_light(extended);
    if (!perceptual && hdr_grade.y != 1.0) {
        // Adjust saturation in linear Rec.709 at constant luminance.
        float luma = dot(extended, vec3(0.2126, 0.7152, 0.0722));
        vec3 chroma = extended - luma;
        float limit = -min(chroma.r, min(chroma.g, chroma.b));
        float saturation = min(hdr_grade.y, luma / max(limit, 1e-30));
        extended = max(luma + saturation * chroma, vec3(0.0));
    }

    // Both curves use the same diffuse white, peak and BT.2020/PQ output.
    float paper_white_nits = max(hdr.x, 1.0);
    float peak_ratio = max(hdr.y, paper_white_nits) / paper_white_nits;
    bool emulate = hdr_reference.z >= 2.0;
    float exponent = hdr_reference.z == 2.0 ? 2.2 : 2.4;
    if (emulate)
        peak_ratio = pow((pow(peak_ratio, 1.0 / exponent) + 0.055) / 1.055, 2.4);
    vec3 clamped = clamp(extended, 0.0, 1e8);
    bool psycho = hdr.w >= 1.0;
    vec3 mapped = psycho
        ? psycho35(clamped, peak_ratio, neutwo(0.18, peak_ratio))
        : vec3(neutwo(clamped.r, peak_ratio), neutwo(clamped.g, peak_ratio),
               neutwo(clamped.b, peak_ratio));
    if (emulate) mapped = display_gamma(mapped, exponent);
    vec3 rec2020 = psycho ? mapped : BT709_TO_BT2020 * mapped;
    float luma = dot(rec2020, vec3(0.2627, 0.6780, 0.0593));
    if (hdr_reference.z == 0.0 && hdr_grade.z > 0.0 && hdr_grade.z != 1.0 && luma > 0.0 && luma < 1.0) {
        float gain = pow(luma, hdr_grade.z - 1.0);
        // Shadow lift can push a saturated channel over peak. Limit all three
        // together so brightening a dark color does not rotate its hue.
        if (hdr_grade.z < 1.0)
            gain = min(gain, peak_ratio / max(rec2020.r, max(rec2020.g, rec2020.b)));
        rec2020 *= gain;
    }
    c0 = vec4(pq(max(rec2020, vec3(0.0)) * paper_white_nits), 1.0);
}
