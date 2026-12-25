// SPDX-License-Identifier: MIT
#pragma once
namespace MarbleDisplay {
constexpr unsigned layers = 4;
constexpr unsigned slots = 3 * layers; // shown, parked and incoming
constexpr unsigned flushMask = 0x7u | (1u<<18) | (1u<<6); // VIG0..3 and LM0
constexpr unsigned keys = 3 * layers;  // shown, armed and reserved
constexpr unsigned slotMask = 0xfff;   // DPU mappings use aligned 4 KiB pages
static_assert(slots <= slotMask, "DPU slot index");
}
