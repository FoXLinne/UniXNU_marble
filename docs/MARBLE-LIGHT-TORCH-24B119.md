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

## Sensor checks and Control Center

With the control added through the normal Control Center editor, the
system34 integrated build reported a native glyph, 50 and 100 mA steps
and a clean off state. SpringBoard reports only capability bits in
`marble_flashlight_stats[21]`. The fallback supplies an SF Symbol only
when the matching module has no image. It never changes the user's layout.

The host checks below work without a phone. The FastRPC fixtures use
the two headers staged under `$GENERATED/xigua` by the existing cellular
build. Their digests are listed in `package/xigua/UPSTREAM.json`.
Use local split SLPI firmware and the matching vendor configuration
directory for the optional stock-input checks.

```sh
python3 scripts/tests/check_marble_sensor_usb.py
python3 scripts/tests/check_marble_slpi_firmware.py "$SLPI_STOCK"
python3 scripts/prepare_marble_sensor_registry.py "$VENDOR_CONFIG" "$OUT/vendor.bin"
for n in sensor_hid sensor_listener sensor_rpc sensor_registry sensor_files sensor_service motion26 torch thermal_probe thermal_pairs thermal_policy; do
    xcrun clang++ -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined \
        -I "$GENERATED" "package/tests/marble_$n.cpp" -o "$OUT/$n" || exit 1
    case "$n" in
        sensor_registry) "$OUT/$n" "$OUT/vendor.bin" "$VENDOR_CONFIG" ;;
        sensor_files|sensor_service) "$OUT/$n" "$OUT/vendor.bin" ;;
        *) "$OUT/$n" ;;
    esac || exit 1
done
```

`package/ios27-runtime/userspace/MarbleMotionCheck.m` is a standalone
CoreMotion diagnostic. It needs ten fresh, finite samples from each of
the accelerometer and gyroscope to pass. It is not installed at boot.
The host compiled this diagnostic for arm64e. A device pass requires
running it separately. The [thermal notes](MARBLE-THERMAL-24B119.md)
describe the two TSENS controllers and the opt-in CPU ceilings.
