# Marble camera bring-up on 24B119

The iOS 27 boot driver publishes a read-only route inventory and samples
the MCLK and RESET pin state. It does not enable camera rails, issue CCI
transactions or start DMA. The camera is still unavailable for capture.
The optional power/CCI ID probe is deferred until after XNU owns the system.
Normal candidates may keep `rootstage-runtime-usb=3` for the read-only survey,
but must omit `marble-camera-id-probe=1` during firmware handoff. The explicit
flag is reserved for a controlled system-state diagnostic because the probe
changes PMIC, GPIO and MCLK state and can otherwise prevent handoff.
The integrated system32d build returned four routes and a valid TLMM mapping.
The IDs below come from the stock module files. None was read from a live chip.

| Slot | Sensor | CCI/master | PHY | 7-bit SID | ID register | Expected ID | Modes |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 0 | OV64B40 | 0/1 | 2 | 0x10 | 0x300a | 0x5664 | 8 |
| 1 | S5K3P9SP04 | 0/0 | 3 | 0x10 | 0x0000 | 0x3109 | 4 |
| 2 | IMX355 | 0/0 | 0 | 0x1a | 0x0016 | 0x0355 | 3 |
| 3 | GC02M1 | 1/0 | 1 | 0x37 | 0x00f0 | 0x02e0 | 1 |

The decoder follows QTI Parameter Parser 3.4 records and checks each module
against the live DTS and its recorded digest. It retains wire widths, delays,
stream controls and non-scalar operations. The GC02M1 host transaction tests
use the 201 register pairs from the local vendor module. The power and sensor
templates are host-tested only. They are not connected to the boot driver.
`marble-camera-id-probe=1` enables the existing diagnostic sequence after the
read-only survey has passed. It is not a capture path.

## Reproduce offline

Set `VENDOR` to a local marble EROFS vendor image, `OUT` to a scratch directory
and `MODULES` to a directory containing the four stock
`com.qti.sensormodule.marble_*.bin` files from `/lib64/camera` in that image.
The inventory script needs `dump.erofs`. Generated register tables stay local.

```sh
python3 scripts/marble_camera_profile.py "$VENDOR" --header "$OUT/routes.inc" > "$OUT/profiles.json"
cmp "$OUT/routes.inc" package/MarbleCameraRoutes.inc
python3 scripts/marble_camera_modes.py "$OUT/profiles.json" "$MODULES" "$OUT/modes.json" --macro-init "$OUT/init.bin"
python3 scripts/tests/check_marble_camera_modes.py "$OUT/profiles.json" "$MODULES"
for name in marble_camera_rails marble_gc02m1; do
  clang++ -std=c++17 -Wall -Wextra -Werror -fsanitize=undefined \
    "package/tests/$name.cpp" -o "$OUT/$name" && "$OUT/$name" "$OUT/init.bin"
done
```

The host tests exercise 44 PM8008J transfer failure points and 222 sensor
transaction failures. Next, establish exclusive SE5 access alongside the USB
repeater, confirm parent supplies and clock ownership, then read the GC02M1
ID. RAW10 capture also requires the board CSIPHY, CSID/IFE, SMMU and an iOS
camera service adapter. No frame delivery or camera flash has been verified.

Board references include `firmware/inputs/marble_live.dts`, the stock camera
modules and the [MiCode marble kernel](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/marble-s-oss)
drivers for Cape pinctrl, camcc-waipio and PM8008.
