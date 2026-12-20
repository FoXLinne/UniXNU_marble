/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef XIGUA_BASEBAND_CONTROL_CONTEXT_H
#define XIGUA_BASEBAND_CONTROL_CONTEXT_H
#include <stdint.h>
typedef struct { uint64_t epoch, deadline_ms; unsigned admitted; } XiguaBasebandControlContext;
#ifdef __cplusplus
extern "C" {
#endif
/* MPSS reports control admission independently of packet/WDA readiness. */
void xigua_baseband_control_context(uint64_t epoch, unsigned admitted, uint64_t deadline_ms);
#ifdef __cplusplus
}
#endif
static inline int xigua_baseband_control_context_ready(XiguaBasebandControlContext c, uint32_t now)
{
    return c.epoch && c.admitted == 1 && c.deadline_ms <= UINT32_MAX && now < c.deadline_ms;
}
#endif
