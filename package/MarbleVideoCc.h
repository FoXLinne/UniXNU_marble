/* SPDX-License-Identifier: GPL-2.0-only */
/* SM7475 (marble / qcom,sm8475-videocc + gcc-sm8450) video clocks, PLL0/PLL1, and GDSC domains (MVS0C, MVS0). */
#ifndef MARBLE_VIDEO_CC_H
#define MARBLE_VIDEO_CC_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define MARBLE_GCC_BASE 0x00100000ULL
#define MARBLE_GCC_SIZE 0x001f4200ULL
#define MARBLE_VIDEO_CC_BASE 0x0aaf0000ULL
#define MARBLE_VIDEO_CC_SIZE 0x00010000ULL

enum marble_video_cc_window {MarbleVideoGcc, MarbleVideoCc};
enum marble_video_cc_step {
    MarbleVideoStepNone, MarbleVideoStepMvs0cGdsc, MarbleVideoStepAxiClock, MarbleVideoStepPll0Lock,
    MarbleVideoStepRcg, MarbleVideoStepCtrlClock, MarbleVideoStepMvs0Gdsc, MarbleVideoStepHwClock, MarbleVideoStepHwMode,
};

struct marble_video_cc_io {
    void *context;
    uint32_t (*read)(void *context, enum marble_video_cc_window, uint32_t offset);
    void (*write)(void *context, enum marble_video_cc_window, uint32_t offset, uint32_t value);
    void (*delay_us)(void *context, unsigned us);
};

struct marble_video_cc_state {
    bool configured, controller_on, hardware_on;
    uint32_t mvs0_hz, mvs0_div, mvs0c_div;
    uint32_t failed_step, failed_value;
};

bool marble_video_cc_mvs0_rate_supported(uint32_t hz);
bool marble_video_cc_configure(const struct marble_video_cc_io *, struct marble_video_cc_state *, uint32_t mvs0_hz);
bool marble_video_cc_controller_on(const struct marble_video_cc_io *, struct marble_video_cc_state *);
bool marble_video_cc_hardware_on(const struct marble_video_cc_io *, struct marble_video_cc_state *);
bool marble_video_cc_hardware_mode(const struct marble_video_cc_io *, struct marble_video_cc_state *, bool hardware);
void marble_video_cc_hardware_off(const struct marble_video_cc_io *, struct marble_video_cc_state *);
void marble_video_cc_controller_off(const struct marble_video_cc_io *, struct marble_video_cc_state *);
#ifdef __cplusplus
}
#endif
#endif
