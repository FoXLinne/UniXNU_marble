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
is therefore unclaimed. Current scanout uses linear surfaces.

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

## Physical refresh experiment

On system41 the software reported 120 Hz while the DSI vertical total
was 4832 lines, corresponding to the panel's 60 Hz mode. The driver's
existing M16T mode switch changed it to 2432 lines. The change was tested
with the same image, linear surfaces and no UBWC register changes.

| Observed interval | Before | After |
| --- | ---: | ---: |
| Sample count (transition excluded) | 80 | 311 |
| Median | 16.708 ms | 8.361 ms |
| P95 | 17.422 ms | 16.689 ms |
| Below 10 ms | 0 | 281 |

There were no late acknowledgements or pending timeouts over 413 commits.
The ring measures completed scanout latches and excludes the actual switch.
These are short startup and lock-screen segments with changing content.
They cannot establish sustained app FPS or a compression speedup.

The optional MARBLE_AUTO_PANEL=1 build uses the mode 2 thermal sampler.
It requests 120 Hz only when the compositor requests 120, the panel is
awake, telemetry is valid and there is recent scanout activity. It requests
60 Hz for low activity, missing telemetry, a die sample at or above 87°C or
a battery at or above 40°C. After a heat event the recovery thresholds
are 80°C and 38°C. The existing worker checks the physical line totals and
the policy stops scheduling further changes after a worker error.
These are experimental software thresholds. Hardware protections remain active.

## Automatic timing verification

With the option enabled on system42 the driver made two requests and
completed both. The first readback was 4832 → 2432 lines at 120 Hz.
After one lock-screen wake the second was 2432 → 4832 lines at 60 Hz.
The host issued no panel commands. The observer recorded 402 latches,
zero late acknowledgements and zero pending timeouts. Of 401 intervals,
230 were between 7 and 9.5 ms. The sample spans startup, sleep and wake.
The heat-triggered path was exercised by host tests only.

Run the local checks against the observer directory after verification.

```sh
python3 scripts/check_marble_sensor_run.py "$RUN" --standby --panel --return-60
```
