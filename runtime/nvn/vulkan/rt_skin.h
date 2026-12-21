#pragma once

// XCDE's current pose uses the first ushort in stream 0 to address a 3x4
// model-view matrix. Stream 2 holds current and previous positions. Only
// overwrite current XYZ in our private BLAS input, never the game's buffer.
static const char rt_skin_source[] =
    "#version 460\n"
    "#extension GL_EXT_buffer_reference : require\n"
    "layout(local_size_x=64) in;\n"
    "layout(buffer_reference, std430, buffer_reference_align=4) buffer Words { uint w[]; };\n"
    "layout(push_constant) uniform Params { Words data; uint count, stride, matrices; } pc;\n"
    "float readf(uint i) { return uintBitsToFloat(pc.data.w[i]); }\n"
    "void main() {\n"
    "    uint i = gl_GlobalInvocationID.x; if (i >= pc.count) return;\n"
    "    uint uv = pc.count * 8u;\n"
    "    uint bone = pc.data.w[uv + i * pc.stride] & 65535u;\n"
    "    uint v = i * 8u;\n"
    "    vec4 p = vec4(readf(v), readf(v+1), readf(v+2), 1.0);\n"
    "    uint m = uv + pc.count * pc.stride + bone * 12u;\n"
    "    for (uint j=0; j<3; ++j, m+=4) {\n"
    "        float x = 0.0;\n"
    "        if (bone < pc.matrices) x = dot(p, vec4(readf(m), readf(m+1), readf(m+2), readf(m+3)));\n"
    "        pc.data.w[v+j] = floatBitsToUint(x);\n"
    "    }\n"
    "}\n";
