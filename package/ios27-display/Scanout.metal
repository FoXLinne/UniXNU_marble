// SPDX-License-Identifier: MIT
#include <metal_stdlib>
using namespace metal;

inline uint opaque(uint pixel) { return pixel | 0xff000000u; }
inline uint convert_pixel(device const uint *src, device const uint *codes) {
    uint rg = src[0], ba = src[1];
    return 0xff000000u | (codes[rg & 65535] << 16) | (codes[rg >> 16] << 8) | codes[ba & 65535];
}
kernel void scanout_opaque(device const uint *src [[buffer(0)]], device uint *dst [[buffer(1)]],
                           constant uint4 &p [[buffer(3)]], uint2 xy [[thread_position_in_grid]]) {
    if (xy.x < p.x && xy.y < p.y)
        dst[xy.y*p.w + xy.x] = opaque(src[xy.y*p.z + xy.x]);
}
kernel void scanout_convert(device const uint *src [[buffer(0)]], device uint *dst [[buffer(1)]],
                            device const uint *codes [[buffer(2)]], constant uint4 &p [[buffer(3)]],
                            uint2 xy [[thread_position_in_grid]]) {
    if (xy.x < p.x && xy.y < p.y)
        dst[xy.y*p.w + xy.x] = convert_pixel(src + xy.y*p.z + 2*xy.x, codes);
}
kernel void scanout_scale(device const uint *src [[buffer(0)]], device uint *dst [[buffer(1)]],
                          device const uint *codes [[buffer(2)]], constant uint *p [[buffer(3)]],
                          uint2 xy [[thread_position_in_grid]]) {
    if (xy.x >= p[4] || xy.y >= p[5]) return;
    uint x = xy.x*p[0]/p[4], y = xy.y*p[1]/p[5];
    device const uint *row = src + y*p[2];
    dst[xy.y*p[3] + xy.x] = p[8] == 1 ? opaque(row[x]) : convert_pixel(row + 2*x, codes);
}
