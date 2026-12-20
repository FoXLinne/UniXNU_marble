# Marble UBWC decision

The stock Marble display module confirms the same four MDSS offsets as
[Sheng](https://github.com/UniXNU/UniXNU-sheng/blob/358df514adf25918951b6391954964776d215315/package/ShengDpu9Backend.cpp#L82-L103).
The decoder-dependent control value needs a Marble readback. An unverified
surface could stall a CTL flush or blank the panel.

`package/MarbleUbwcPolicy.h` adds the safe part of the sheng approach. A future
backend must prove the decoder version and HBB at runtime, validate every
surface geometry and metadata/body allocation, and fall back to linear scanout
on any mismatch. The policy is deliberately not wired to the display writer
until those board-specific values are measured. The expected frame-rate gain
is therefore unclaimed. Current scanout uses linear surfaces.

## Board evidence and bounds

The full marble Android DTS declares UBWC mode 4, SDE version 0x400,
static 1 and swizzle 6. The highest-bank-bit property is a vector
of two DDR type and bank code pairs (8, 3) and (7, 2). Both the full and
repository DTS specify DDR type 8. The stock msm_drm.ko sde_top_parse_dt
(.text 0xdf27c–0xdf33c) walks 8-byte pairs and stores the matching code
at catalog offset 0x970. The code is 3, equivalent to HBB 16 in Sheng.

At .text 0xf19e4 sde_hw_reset_ubwc reads MDSS+0x58. For decoder high
halves 0x4000 and 0x4003 the stock path combines swizzle 6, spread 1,
code 3 and macrotile 1 as 0x103e at 0x144. With the DTS 4.0 format
the respective CTRL_2 values at 0x150 are 2 and 3. Prediction at 0x154
is 1. Sheng deliberately uses 2 for both. These are conditional offline
results. The actual decoder, producer and GPU allocation remain unverified.

```sh
dump.erofs --cat --path=/lib/modules/msm_drm.ko "$VENDOR_DLKM" > "$OUT/msm_drm.ko"
python3 scripts/marble_ubwc_profile.py "$OUT/msm_drm.ko" "$DTS" firmware/inputs/marble_live.dts
python3 scripts/tests/check_marble_ubwc_profile.py
```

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

## Live MDSS readback on system46

The existing panel worker sampled four MDSS registers twice, in opposite
orders, after each successful automatic timing change. The host saw 13
consistent observations of the retained snapshots. The decoder reported
0x40000000, static control 0x103e, CTRL_2 2 and prediction 1. All match
the Marble stock calculation. The display switched 60 → 120 → 60 Hz
and 296 commits completed without late acknowledgements or timeouts.

The current 4320-byte linear pitch is incompatible with the modeled RGB
companion layout. The display worker only reads these registers. Do not
reinterpret the existing linear framebuffer as a compressed surface.

```sh
python3 scripts/marble_ubwc_readback.py "$RUN"
```

system47 repeated the stock register match in 15 observations.
The observer recorded 427 latches without late acknowledgements or
timeouts and one verified 60 to 120 Hz change. The device stayed asleep
before returning to the bootloader, so this run did not observe the
reverse transition. Scanout remained linear.

## Producer and lifetime constraints

In the 24B119 source, NativeGOPPresenter::configureScanout enforces
three slots with the existing linear pitch. completeSwap verifies the
offered sequence and calls native_gop_scanout_present with only a slot
index. MarbleScanout then changes each active pipe's address and asks
the display to latch it. There is no allocation identity, compressed
pitch, metadata offset or completion token for another surface in that
call. A decoder match alone cannot change what the GPU produces.

The firmware reservation is 0x2b00000 bytes. Its fallback and three
linear slots take 4 × 0x9e4000 bytes, leaving 3,604,480 bytes. One
modeled companion takes 10,522,624 bytes, or 10,534,912 after rounding
up to a 16 KiB allocation. The tail cannot hold even one companion.

[Sheng's registry](https://github.com/UniXNU/UniXNU-sheng/blob/358df514adf25918951b6391954964776d215315/package/ShengDpu9Backend.cpp#L805-L874)
associates a retained companion with the linear allocation. On Marble
the association also needs the completed swap sequence. Keep the
linear path valid until the companion is ready, prohibit replacement
while displayed or pending, and retain both buffers on latch failure.

## Host ownership test

`MarbleUbwcCompanion.h` models three slots. An accepted compressed
submission must have a fresh sequence, a unique retained descriptor
token, a matching completed producer sequence, and a ready linear
fallback. Only a matching latch releases the previous token. A missing
acknowledgement holds both slots. A decoder fault disables subsequent
compressed submissions for this presenter instance.

```sh
clang++ -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined \
  package/tests/marble_ubwc_companion.cpp -o "$OUT/companion"
"$OUT/companion"
```

This is a host model. The caller still has to retain actual GPU
descriptors and provide a completed compressed surface. The device
image continues to use the linear presenter.

The system49 device run recorded 287 native 1080 × 2400 transfers,
285 latch acknowledgements and no wait timeouts or late latches.
The panel switched 60 → 120 → 60 Hz with zero panel errors.
These are linear boot and lock-screen observations. They establish
neither application frame rate nor a UBWC performance benefit.
