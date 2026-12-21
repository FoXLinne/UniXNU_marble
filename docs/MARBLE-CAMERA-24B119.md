# Marble cameras on iOS 27.2 (24B119)

The four physical sensors have produced RAW10 in local RAM diagnostics.
The CMIO provider is experimental. AVFoundation did not enumerate a usable
video device in the system67 inventory (exit status 0x80). Preview, capture
from Camera.app, lens switching, autofocus, recording and saving photos still
need device validation. The display of an app icon or a route is insufficient.

## Evidence from the integrated board builds

| Slot | Sensor | Observed ID | RAW10 (pixels) | Bytes | Host NV12 (pixels) | Run |
| ---: | --- | --- | --- | ---: | --- | --- |
| 0 | OV64B40 wide | 0x5664 | 1920 × 1080 | 2,592,000 | 960 × 540 | system62 |
| 1 | S5K3P9SP04 front | 0x3109 | 2304 × 1296 | 3,732,480 | 1152 × 648 | system62 |
| 2 | IMX355 ultra wide | 0x0355 | 1640 × 928 | 1,915,392 | 820 × 464 | system62 |
| 3 | GC02M1 macro | 0x02e0 | 1600 × 1200 | 2,400,000 | 800 × 600 | system57 |

System62 produced two different frames per tested module with a single
power-up per module. The wide camera required the M16T C-PHY rate table.
The other three sensors use D-PHY. The four local samples passed host
IOSurface, NV12 and CMSampleBuffer checks. The results above predate this
upstream split. No new device run is claimed for either PR branch.

## What runs

* With default inputs, `MarbleCamera.cpp` publishes four wiring records and
  reads pin/clock state. The ID in `marble_camera_stats[5 + 6 * slot]` is a
  profile expectation. Physical identification happens on the control bus.
* The diagnostic build shares a TCS0 lock with Wi-Fi and touch. It checks
  power and clock ownership, serializes the modules and routes IFE Lite
  through a translated SMMU context. CPU pages are 16 KiB, I/O leaves
  are 4 KiB. A reused context must match the disabled bank and previous
  table root. Check completion, row coverage, guard bytes and teardown.
* Power diagnostics require the resident USB RAM configuration. No probe
  argument means no exposure. Modes 1–10 exercise identification, standby,
  clocks and ownership up to the compiled level. **Modes 11 and 12 take
  pictures automatically** after the delayed worker starts. Mode 11 is
  macro only. Mode 12 runs ultra wide, front and wide in order. Use those
  modes only in a controlled scene with permission.
* Mode 13 is on demand. A dedicated client entitlement and an exclusive
  open protect the pixel copy. The agent runs as mobile, checks the CMIO
  client's video authorization and submits samples only to an attached
  stream with clients. The shared copy is read-only to userspace and is
  cleared on close. A cleanup fault quarantines the session. Each request
  still brings up and stops the sensor. Timer rate is not measured FPS.
* The system68 changes add a discovery session and 16 event counters
  (`marble_camera_events`, see `MarbleCameraABI.h`). Use them to distinguish
  enumeration, authorization, start and delivery. They contain no images.

## Reproducing the checks

Run from the board repository with macOS, Xcode and Python 3.11 or newer.
The basic suite uses no device, private firmware or image samples.

```sh
bash scripts/tests/check_marble_camera_host.sh
```

For the extended suite use a matching local vendor EROFS image, its four
sensor module files, the board camera HAL and camera.ko. Keep generated
inputs outside the checkout. The profile tool uses dump.erofs. All paths
below refer to the developer's own inputs.

```sh
python3 scripts/marble_camera_profile.py "$VENDOR" --header "$OUT/routes.inc" > "$OUT/profiles.json"
cmp "$OUT/routes.inc" package/MarbleCameraRoutes.inc
python3 scripts/marble_camera_modes.py "$OUT/profiles.json" "$MODULES" "$OUT/modes.json" --macro-init "$OUT/macro.bin"
python3 scripts/marble_camera_phy.py "$HAL" "$CAMERA_KO" "$OUT/modes.json" \
    --macro "$MODULES/com.qti.sensormodule.marble_ofilm_gc02m1_macro_i.bin" --lanes-out "$OUT/lanes.bin"
bash scripts/tests/check_marble_camera_host.sh "$OUT/profiles.json" "$MODULES" "$OUT/lanes.bin" "$CAMERA_KO"
```

For a full receiver build set `MARBLE_CELLULAR=1` for the shared SMMU
objects, `MARBLE_CAMERA_POWER_SURVEY=1`, `MARBLE_CAMERA_RECEIVER=1`,
`MARBLE_GC02M1_INIT=$OUT/macro.bin`, `MARBLE_PHY_LANES=$OUT/lanes.bin`,
`MARBLE_MODULE_MODES=$OUT/modes.json` and `MARBLE_CAMERA_KO=$CAMERA_KO`
before the normal driver build. The build verifies the input digests.
Regenerate the staged board sources after switching branches.

To include the provider, pass `--camera-kit` pointing to
[QcomCamera e84684d](https://github.com/UniXNU/QcomCamera/tree/e84684dd850a3c9e4bd5dd3c1ed680af861c92af)
to `scripts/assemble_ios27_runtime.py`. The optional `--camera-inventory`
adds a one-shot AVFoundation query. The assembler signs the agent and
merges its jobs after the other services. Pair that runtime with
`marble-camera-id-probe=13`. The optional `--marble-camera-discovery`
requires the torch driver from PR #3. `--marble-camera-front` extends that
allowlist with the front presence flag. Neither option binds an Apple ISP.
Use only a temporary RAM image with resident USB. Keep all vendor tables,
firmware, device logs, RAW captures and generated images local.
