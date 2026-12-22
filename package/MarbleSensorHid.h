// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
namespace MarbleSensorHid {
// Apple motion services use g (opposite to proper acceleration) and rad/s.
// Signed decimal HID units keep conversion out of kernel floating point.
inline int32_t axis(unsigned index,int32_t raw) {
    int64_t v=raw;
    if (!index) {
        v=-v*1000000;
        v=(v+(v>=0?4903325:-4903325))/9806650;
    }
    return int32_t(v>32767?32767:v< -32767?-32767:v);
}
inline bool decode(unsigned i, const uint32_t *s, uint64_t last, uint64_t &ticks, int32_t (&value)[3]) {
    if (i>=4 || !s || s[16]!=1 || !(s[28]&s[108]&(1u<<i))) return false;
    const auto *uid=s+32+i*4;
    const auto *v=s+80+i*7;
    uint64_t time=uint64_t(v[2])<<32|v[1];
    if (!(uid[0]|uid[1]|uid[2]|uid[3]) || !v[0] || (v[0]&1) || time<=last) return false;
    if ((v[3]&255)!=(i==2?1u:3u)) return false;
    unsigned mid=v[3]>>8;
    if (i==3 ? ((mid!=769 && mid!=1031) || v[4]>1) : mid!=1025) return false;
    if (i==2 && int32_t(v[4])<0) return false;
    for (unsigned j=0;j<3;++j) value[j]=i<2?axis(i,int32_t(v[4+j])):int32_t(v[4+j]);
    ticks=time;return true;
}
// Each service has a separate application collection. Motion axis usages
// feed IOHIDEventDriver::handleAccelReport / handleGyroReport. Logical and
// physical ranges coincide and exponent -3 is applied by IOHIDFamily.
constexpr uint8_t accel[]={
    0x06,0x00,0xff,0x09,0x03,0xa1,1,0x05,0x20,0x09,0x73,0xa1,0,
    0x0a,0x53,4,0x0a,0x54,4,0x0a,0x55,4,0x16,1,0x80,0x26,0xff,0x7f,
    0x36,1,0x80,0x46,0xff,0x7f,0x55,0x0d,0x75,16,0x95,3,0x81,2,0xc0,0xc0};
constexpr uint8_t gyro[]={
    0x06,0x00,0xff,0x09,0x09,0xa1,1,0x05,0x20,0x09,0x76,0xa1,0,
    0x0a,0x57,4,0x0a,0x58,4,0x0a,0x59,4,0x16,1,0x80,0x26,0xff,0x7f,
    0x36,1,0x80,0x46,0xff,0x7f,0x55,0x0d,0x75,16,0x95,3,0x81,2,0xc0,0xc0};
constexpr uint8_t light[]={
    0x05,0x20,0x09,0x41,0xa1,1,0x0a,0xd1,4,0x15,0,0x27,0xff,0xff,0xff,0x7f,
    0x55,0x0d,0x75,32,0x95,1,0x81,2,0xc0};
constexpr uint8_t prox[]={
    0x05,0x0c,0x0a,0x09,0x01,0xa1,1,0x0a,0x09,0x01,
    0x15,0,0x25,1,0x75,8,0x95,1,0x81,2,0xc0};
struct Spec { const char *name; const uint8_t *desc; unsigned len,bytes,usage,page; };
constexpr Spec specs[]={
    {"Marble Accelerometer",accel,sizeof accel,6,3,0xff00},
    {"Marble Gyroscope",gyro,sizeof gyro,6,9,0xff00},
    {"Marble Ambient Light",light,sizeof light,4,0x41,0x20},
    {"Marble Proximity",prox,sizeof prox,1,9,0x000c}
};
inline void encode(unsigned i,const int32_t (&value)[3],uint8_t (&out)[6]) {
    for(unsigned j=0;j<specs[i].bytes;j++)
        out[j]=uint8_t(uint32_t(value[i<2?j/2:0])>>(8*(i<2?j%2:j)));
}
}
