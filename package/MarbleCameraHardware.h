// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

/* Addresses are extracted from the complete marble DTS at
 * sheng-mainline-16k/uefi-sheng/Resources/DTBs/marble.dts.  They are kept in
 * one board manifest so a future single-frame path cannot accidentally use
 * SM8550 or another board's camera blocks. */
namespace MarbleCameraHardware {
constexpr uint64_t kCamCc = 0x0ade0000ull;
constexpr uint64_t kCamCpas = 0x0ac13000ull;
constexpr uint64_t kCci[2] = {0x0ac15000ull, 0x0ac16000ull};
constexpr uint64_t kCsiphy[6] = {0x0ace4000ull, 0x0ace6000ull, 0x0ace8000ull,
                                 0x0acea000ull, 0, 0x0acee000ull};
constexpr uint64_t kCsid[3] = {0x0acb7000ull, 0x0acb9000ull, 0x0acbb000ull};
constexpr uint64_t kIfe[3] = {0x0ac62000ull, 0x0ac71000ull, 0x0ac80000ull};
constexpr uint64_t kCsidLite0 = 0x0acc6000ull;
constexpr uint64_t kIfeLite0 = 0x0acc6000ull;
constexpr uint64_t kCamSmmu = 0x15000000ull;
constexpr unsigned kRearSensorCsiphy = 2;
constexpr unsigned kFrontSensorCsiphy = 3;
constexpr unsigned kMacroSensorCsiphy = 1;
constexpr unsigned kCciRear = 0;
constexpr unsigned kCciFront = 0;
constexpr unsigned kCciMacro = 1;
}
