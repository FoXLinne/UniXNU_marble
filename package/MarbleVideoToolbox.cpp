/* SPDX-License-Identifier: GPL-2.0-only */
/* Publishes AppleVideoToolboxParavirtualizationDriver once MarbleVideo.cpp has the VPU2 platform ready. */
extern "C" int vt_paravirt_attach(void);
extern "C" volatile int native_vtpv_stats[4];
volatile int native_vtpv_stats[4];

extern "C" void qcom_iris_video_publish(void)
{
    native_vtpv_stats[0] = vt_paravirt_attach() ? -1 : 1;
}
