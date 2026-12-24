// SPDX-License-Identifier: BSD-2-Clause-Patent
// 24B119 Apple80211 request 20 and CoreWiFi notifications.
struct assoc_request27 {
  uint32_t version;
  uint16_t mode, unused;
  uint32_t auth_lower, auth_upper;
  assoc_parameters network;
  uint8_t rest[0x290 - 0x8c];
};
struct assoc_event27 {
  uint8_t attempts[10][52];
  uint32_t reserved[2], reason, result, has_result;
};
struct bssid_event27 { uint8_t bssid[6], reserved[0x12]; uint32_t reason; };
struct lqm_event27 {
  uint8_t has_rssi;
  uint8_t pad0[3];
  int32_t rssi;
  uint8_t has_per_core_rssi;
  int8_t core0_rssi;
  int8_t core1_rssi;
  uint8_t has_noise;
  int16_t noise;
  uint8_t has_snr;
  uint8_t pad1;
  int16_t snr;
  uint8_t rest[0x250 - 0x12];
};
static_assert(sizeof(assoc_request27) == 656 && __builtin_offsetof(assoc_request27, network) == 0x10);
static_assert(sizeof(assoc_event27) == 540 && __builtin_offsetof(assoc_event27, result) == 0x214);
static_assert(sizeof(bssid_event27) == 28 && __builtin_offsetof(bssid_event27, reason) == 0x18);
static_assert(sizeof(lqm_event27) == 0x250 &&
              __builtin_offsetof(lqm_event27, rssi) == 0x04 &&
              __builtin_offsetof(lqm_event27, has_per_core_rssi) == 0x08 &&
              __builtin_offsetof(lqm_event27, core0_rssi) == 0x09 &&
              __builtin_offsetof(lqm_event27, core1_rssi) == 0x0a &&
              __builtin_offsetof(lqm_event27, has_noise) == 0x0b &&
              __builtin_offsetof(lqm_event27, noise) == 0x0c &&
              __builtin_offsetof(lqm_event27, has_snr) == 0x0e &&
              __builtin_offsetof(lqm_event27, snr) == 0x10);
static constexpr unsigned kEvRsnHandshakeDone = 20;
static constexpr unsigned kEvRssiChanged = 39;
static constexpr unsigned kEventFilter = 564;
static constexpr unsigned kWpa2Personal = 0x8;
