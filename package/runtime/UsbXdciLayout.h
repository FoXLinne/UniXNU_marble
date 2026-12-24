#pragma once
// AppleUSBXDCI, 24B119. The register accessors use the mapping at 0x450.
static_assert(sizeof(AppleUSBXDCI) == 0x2650, "24B119 AppleUSBXDCI layout");
constexpr unsigned kXdciMap = 0x448, kXdciRegisters = 0x450;
constexpr unsigned kXdciPeriodic = 0x58c, kXdciParameters = 0x2628;
