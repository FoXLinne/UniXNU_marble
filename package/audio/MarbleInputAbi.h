// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Read-only, nonblocking S16 native-endian mono. Only audiomxd owns this
// endpoint. A synchronous read renews demand. Closing revokes demand.
#define MARBLE_INPUT_SERVICE "MarbleAudioInput"
#define MARBLE_INPUT_PULL 0u
#define MARBLE_INPUT_RATE 48000u
#define MARBLE_INPUT_MAX_FRAMES 1536u
#define MARBLE_INPUT_LEASE_MS 180u
