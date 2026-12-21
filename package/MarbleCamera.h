// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
extern "C" {
extern volatile uint32_t marble_camera_stats[32];
extern volatile uint32_t marble_camera_stream_plan[16];
void native_marble_camera_start(void);
}
