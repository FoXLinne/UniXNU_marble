/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef XIGUA_BASEBAND_DATA_PROFILE_H
#define XIGUA_BASEBAND_DATA_PROFILE_H
/* The existing XiguaModemDataPort/QcomModemDataPort wire contract. These
 * settings do not authorize DMA or aggregation: the board must retain its
 * independent GET/CSR checks and exclusive IPA/GSI/radio owner. Host only
 * until the CommCenter handover and actual packet hooks are qualified. */
#define QCOM_BASEBAND_MODEM_RX_ENDPOINT 2u
#define QCOM_BASEBAND_MODEM_TX_ENDPOINT 24u
#define QCOM_BASEBAND_DL_MAX_DATAGRAMS 1u
#define QCOM_BASEBAND_DL_MAX_BYTES 2048u
#define QCOM_BASEBAND_UL_MAX_DATAGRAMS 1u
#define QCOM_BASEBAND_UL_MAX_BYTES 2048u
#define QCOM_BASEBAND_QOS_HEADER 0
#define QCOM_BASEBAND_DAP_FIRST 5u
#define QCOM_BASEBAND_DAP_SECOND 0u
#define QCOM_BASEBAND_PDP_MTU 1500u
#endif
