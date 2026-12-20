# Marble light and torch on iOS 27.2 (24B119)

## Build and behavior

Use the 24B119 phone UI and kernel together. The runtime builder enables the
SpringBoard and backboardd bridge with IOKit and the native 1080 × 2400 layout.
Set `MARBLE_SENSOR_VENDOR=1` with the locally prepared sensor registry and
`MARBLE_ALS_BRIDGE=1` for the relative light path. The diagnostic
`MARBLE_ALS_PROBE=1` mode is mutually exclusive with the bridge.

When the standard ALS channel reports zero, the bridge takes a relative signal
from the calibrated stream. It does not publish that signal as lux. A BackBoard
brightness transaction applies the target and reads it back. The policy includes
hysteresis, bounded changes and manual override handling.

The PM8350C torch uses channels 0 and 3, with four combined target currents from
25 to 100 mA. The SpringBoard controller uses the board driver instead of
starting the unavailable AVFlashlight backend. The driver checks ownership,
peripheral type, faults, temperature and register readback. A 6.5-second lease
bounds an abandoned request. There is no photo strobe or beam-width control.

## Device evidence

These observations are from the integrated local RAM builds. The upstream
branch retains its own cellular implementation and has separate host checks.

- **system31** — bright light and removal changed panel codes 702 → 974 → 702.
  BackBoard readback was 31% → 43% → 31%. Lift wake and call proximity blanking
  were also confirmed by the operator on the device.
- **system32d** — the operator confirmed the rear LED physically switched on
  and off. Sample 12 showed step 2 (50 mA target), channel mask 0x09 and
  module enable 0x80. Sample 13 returned both registers to zero. Six enable
  and six disable events were recorded by sample 53, with zero readback
  failures and no UI exits. Other levels were tested on the host only.
- 16 KiB pages, seven XNU CPUs and one resident USB CPU. The debug host
  no longer ends the session after four minutes. Temperature and telemetry
  guards remain external to the image.

Integrated image SHA-256
`589cac684ff0528e813bb2611422ae7bbe949f36233cf0a28d91231125c8d2d0`.
Local evidence under `outputs/UniXNU_marble/ios27_24B119/` includes
`device-system31-usb/physical-results.json` and
`device-system32d-usb/physical-results.json`. No images or device logs are
required in the source tree.

## Host checks

Run from the checkout with an external scratch directory in `$OUT`.

```sh
python3 scripts/tests/check_marble_ssc_protocol.py
python3 scripts/tests/check_marble_ssc_link.py
MARBLE_ALS_BRIDGE=1 python3 scripts/tests/check_marble_ssc_link.py
python3 scripts/tests/check_marble_canvas27.py
for name in marble_motion26 marble_torch; do
  clang++ -std=c++17 -Wall -Wextra -Werror -fsanitize=undefined -I package \
    "package/tests/$name.cpp" -o "$OUT/$name" && "$OUT/$name"
done
```
