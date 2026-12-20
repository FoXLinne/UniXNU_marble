// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    XIGUA_IOA2_RATE = 48000u,
    XIGUA_IOA2_RING_FRAMES = 4096u,          // Exact 16KB page (4096*4), power-of-2, safe for 2x1024 CoreAudio write-ahead + 3-wrap slewed ZTS -> 0 overloads, 0 wrap collisions
    XIGUA_IOA2_OUT_LATENCY_FRAMES = 3360u,   // 1440 steady read lag + 4*480 ADSP flight = 70.0ms
    XIGUA_IOA2_OUT_SAFETY_FRAMES = 144u,     // 3.0ms safety offset
    XIGUA_IOA2_IN_LATENCY_FRAMES = 960u,
    XIGUA_IOA2_IN_SAFETY_FRAMES = 144u,
    XIGUA_IOA2_ACTUATOR_LATENCY_FRAMES = 240u,  // 5.0ms direct kernel LRA path
    XIGUA_IOA2_ACTUATOR_SAFETY_FRAMES = 144u,   // 3.0ms safety offset
    XIGUA_IOA2_ACTUATOR_BUCKET_FRAMES = 369u,   // 7.6875ms (~7692us PM8550B HAP525 LRA period)
    XIGUA_IOA2_ROUTE_SPEAKER = 1u,
    XIGUA_IOA2_ROUTE_RECEIVER = 2u,
};

struct XiguaIOA2SharedState {
    int16_t *speaker_ring;   // XIGUA_IOA2_RING_FRAMES * 2 (stereo L/R int16)
    int16_t *receiver_ring;  // XIGUA_IOA2_RING_FRAMES * 1 (mono int16)
    int16_t *mic_ring;       // XIGUA_IOA2_RING_FRAMES * 1 (mono int16)
    int16_t *actuator_ring;  // XIGUA_IOA2_RING_FRAMES * 1 (mono int16)

    volatile uint32_t published;
    volatile uint32_t speaker_running;
    volatile uint32_t receiver_running;
    volatile uint32_t mic_running;
    volatile uint32_t actuator_running;
    volatile uint32_t wanted_route;     // XIGUA_IOA2_ROUTE_SPEAKER / XIGUA_IOA2_ROUTE_RECEIVER
    volatile uint32_t active_route;     // Hardware-configured route
    volatile uint32_t output_epoch;     // Incremented on Speaker/Receiver IO start or route switch
    volatile uint32_t input_epoch;      // Incremented on HPMic IO start

    volatile uint64_t speaker_anchor_host;
    volatile uint64_t receiver_anchor_host;
    volatile uint64_t mic_anchor_host;
    volatile uint64_t actuator_anchor_host;

    volatile uint32_t speaker_volume;   // 0..100 (default 100)
    volatile uint32_t receiver_volume;  // 0..100 (default 100)

    volatile uint32_t speaker_starts;
    volatile uint32_t receiver_starts;
    volatile uint32_t mic_starts;
    volatile uint32_t actuator_starts;
    volatile uint32_t actuator_envelopes;
    volatile uint32_t actuator_peak;
    volatile uint32_t control_sets;
};

extern struct XiguaIOA2SharedState g_xigua_ioa2_state;

int xigua_ioa2_audio_publish(uint32_t initial_route);
void xigua_ioa2_audio_withdraw(void);
void xigua_ioa2_audio_tick(void);
void xigua_ioa2_on_output_dma(uint32_t route, uint64_t dma_frames, uint64_t now_host);
void xigua_ioa2_on_input_dma(uint64_t dma_frames, uint64_t now_host);
uint64_t xigua_ioa2_client_output_pos(uint32_t route);

// Volume scale in Q15 (0..32768) for 0..100 integer control value (-36 dB..0 dB squared curve, 0=mute).
uint32_t xigua_ioa2_volume_q15(uint32_t vol_0_100);

#ifdef __cplusplus
}
#endif
