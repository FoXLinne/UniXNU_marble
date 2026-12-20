# Marble UBWC decision

The sheng backend is tied to SM8550 DPU9 and MDSS UBWC 4.0 registers. Its
`0x58`, `0x144`, `0x150` and `0x154` programming, HBB encoding and companion
surface layout cannot be copied to marble's SM7475 display path. No verified
marble decoder version, highest-bank-bit contract or companion metadata layout
is present in the current device tree, so enabling it would risk a blank panel
or a permanent CTL flush stall.

`package/MarbleUbwcPolicy.h` adds the safe part of the sheng approach. A future
backend must prove the decoder version and HBB at runtime, validate every
surface geometry and metadata/body allocation, and fall back to linear scanout
on any mismatch. The policy is deliberately not wired to the display writer
until those board-specific values are measured. The expected frame-rate gain
is therefore unclaimed. Current 120 Hz scanout remains linear and stable.
