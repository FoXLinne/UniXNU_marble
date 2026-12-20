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

## Board evidence and bounds

The full marble Android DTS declares UBWC mode 4, SDE version 0x400,
static 1 and swizzle 6. The highest-bank-bit property is a vector
of four cells (8, 3, 7, 2). It does not establish a single runtime HBB
value for this board. None of these properties proves the format and
layout of a specific GPU allocation.

The reference is [ubwcCovers in the Sheng SoC feed](https://github.com/UniXNU/UniXNU-sm8550-common/blob/507be685956d29a7e0f256f44547b732618c5375/kits/Sm8550Platform/dpu/Sm8550Dpu9Planes.h#L268-L274).
The host test models 1080×2400 visible pixels, a 4352-byte pixel pitch,
128 flag bytes per tile row, 600 flag rows and a 77824-byte body offset.
This is a synthetic capacity test. It supplies no hardware proof.
An unfinished GPU fence or decoder error excludes the companion.
A rejected companion must never be scanned as a linear allocation.

Before enabling a pipe, capture the decoder readback and board-specific
bank selection, verify the producer format and mapping, obtain a completed
fence for that allocation and establish an error-free linear baseline.
Compare like-for-like frame intervals, late acknowledgements, pending
timeouts, GPU failures and decoder errors with the same workload.
A 120 Hz refresh request alone cannot demonstrate a frame-rate improvement.
