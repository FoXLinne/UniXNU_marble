// SPDX-License-Identifier: BSD-2-Clause-Patent
// TSENS v2 status decoding from UniXNU-sheng 7ef6081 ThermalProbe.h.
#pragma once
#include <stdint.h>

namespace MarbleGpuThermal {
constexpr uint64_t tm = 0x0c263000, srot = 0x0c222000;
constexpr unsigned THERMAL_STATUS_TEMP_MASK = 0xfff, THERMAL_STATUS_VALID = 1u << 21;
constexpr unsigned THERMAL_CTRL_ENABLE = 1, THERMAL_CTRL_SENSOR_SHIFT = 3;
/* Millidegrees Celsius of a status word's temperature field. */
static inline int32_t thermal_status_mc(uint32_t status)
{
    const uint32_t field = status & THERMAL_STATUS_TEMP_MASK;
    const int32_t tenths = (field & 0x800) ? (int32_t)field - 0x1000 : (int32_t)field;
    return tenths * 100;
}

/* One sensor from up to three reads of its status word, in the order read: the first valid one, otherwise the value two consecutive
 * reads agree on (the later of the two), otherwise none. Returns 1 with *mc set, 0 for none. */
static inline int thermal_pick(const uint32_t *status, unsigned reads, int32_t *mc)
{
    for (unsigned i = 0; i < reads; ++i)
        if (status[i] & THERMAL_STATUS_VALID) {*mc = thermal_status_mc(status[i]); return 1;}
    for (unsigned i = 1; i < reads; ++i)
        if ((status[i] & THERMAL_STATUS_TEMP_MASK) == (status[i - 1] & THERMAL_STATUS_TEMP_MASK)) {*mc = thermal_status_mc(status[i]); return 1;}
    return 0;
}

/* Whether a controller's control word enables a sensor. */
static inline int thermal_sensor_enabled(uint32_t ctrl, unsigned sensor)
{
    return (ctrl & THERMAL_CTRL_ENABLE) && ((ctrl >> (THERMAL_CTRL_SENSOR_SHIFT + sensor)) & 1u);
}

// marble_live.dts maps gpuss-0 and gpuss-1 to TSENS0 channels 14 and 15.
template<class Read>
inline int32_t hottest(uint32_t ctrl, Read read) {
    int32_t result = INT32_MIN;
    for (unsigned sensor = 14; sensor <= 15; ++sensor) {
        if (!thermal_sensor_enabled(ctrl, sensor)) continue;
        uint32_t status[3];
        unsigned n = 0;
        do {
            status[n++] = read(0xa0 + 4 * sensor);
        } while (n < 3 && !(status[n - 1] & THERMAL_STATUS_VALID));
        int32_t mc;
        if (thermal_pick(status, n, &mc) && mc > result) result = mc;
    }
    return result;
}
}
