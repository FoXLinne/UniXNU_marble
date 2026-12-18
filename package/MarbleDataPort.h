// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "xigua/XiguaBasebandDataProfile.h"
// SM7475 APPS_WAN_CONS is pipe 23. Pipe 24 belongs to a different client.
// Embedded endpoint, interface, QMAP framing and MTU are the xigua profile.
#undef QCOM_BASEBAND_MODEM_TX_ENDPOINT
#define QCOM_BASEBAND_MODEM_TX_ENDPOINT 23u
#define QCOM_BASEBAND_WDA_READBACK 1
#include "xigua/coachz_bb_data.h"
