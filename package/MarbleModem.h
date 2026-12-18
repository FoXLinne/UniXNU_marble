/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MARBLE_MODEM_H
#define MARBLE_MODEM_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

void marble_modem_start(void);
unsigned marble_modem_report(char *out, unsigned capacity);

#ifdef __cplusplus
}
#endif
#endif
