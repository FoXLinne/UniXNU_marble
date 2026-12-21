// SPDX-License-Identifier: BSD-2-Clause-Patent
// Local, versioned configd handoff. IPv4 words are in host byte order.
#pragma once
#include <stdint.h>
#define MARBLE_NET_CONFIG "kern.marble_cellular"
#define MARBLE_NET_REPORT "kern.marble_cellular_report"
#define MARBLE_NET_VERSION 2u
#if defined(MARBLE_VOICE_DIAGNOSTICS) && MARBLE_VOICE_DIAGNOSTICS
#define MARBLE_VOICE_TEST "kern.marble_voice_test"
#define MARBLE_VOICE_INCOMING "kern.marble_voice_incoming"
struct MarblePickupCommand { uint32_t version,operation,generation,wake,epoch; };
// A manual, single-use carrier service call. No address or QMI payload in the ABI.
struct MarbleVoiceCommand { uint32_t version,operation,generation,wake; };
#endif
struct MarbleCellConfig {
    uint32_t version,generation,active,index,mtu,address,mask,gateway,dns1,dns2;
    uint32_t rx,tx,wake,rat,checks;
};
struct MarbleCellReport {
    int32_t version,reads,config_error,active,generation,interface_ok,store,posted;
    int32_t post_error,readback,primary,service_primary,dns_match,withdrawals,attempts,probe;
    int32_t resolved,source_matches,http_ok,tx_delta,rx_delta,verified,system_error,last_wake;
    int32_t ct_samples,ct_status,ct_services,ct_selected,ct_rat,ct_wake,ct_generation,ct_at_read;
};
#ifdef KERNEL
extern "C" void marble_cell_config_set(const MarbleCellConfig *);
#endif
