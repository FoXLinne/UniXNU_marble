// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
extern "C" {
extern volatile uint32_t marble_flashlight_stats[32];
int marble_torch_request(unsigned);
void native_marble_flashlight_start(void);
void native_marble_flashlight_quiesce(void);
}
