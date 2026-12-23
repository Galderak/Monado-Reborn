// Match F16C round-toward-zero, including subnormal weights, on baseline x86-64.
static inline unsigned short ultra_half(float value)
{
    unsigned bits;
    __builtin_memcpy(&bits, &value, sizeof bits);
    unsigned sign = (bits >> 16) & 0x8000;
    unsigned exponent = (bits >> 23) & 255;
    unsigned fraction = bits & 0x7fffff;
    if (exponent < 103) return sign;
    if (exponent <= 112) return sign | ((fraction | 0x800000) >> (126 - exponent));
    if (exponent <= 142) return sign | ((exponent - 112) << 10) | (fraction >> 13);
    if (exponent < 255) return sign | 0x7bff;
    return sign | 0x7c00 | (fraction ? 0x200 | (fraction >> 13) : 0);
}
