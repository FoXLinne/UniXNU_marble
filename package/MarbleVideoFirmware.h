/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MARBLE_VIDEO_FIRMWARE_H
#define MARBLE_VIDEO_FIRMWARE_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define MARBLE_VIDEO_FIRMWARE_PREFIX "firmware/qcom/sm7475/marble"
#define MARBLE_VIDEO_FIRMWARE_PATH "/private/var/ngpu/" MARBLE_VIDEO_FIRMWARE_PREFIX "/vpu20_4v.mbn"
int marble_video_fw_open(const char *path, void **handle, uint64_t *size);
int marble_video_fw_read(void *handle, uint64_t offset, void *to, size_t length);
void marble_video_fw_close(void *handle);
#ifdef __cplusplus
}
#endif
#endif
