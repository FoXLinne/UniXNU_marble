# Marble camera bring-up on 24B119

The default driver publishes a route inventory. On system40, the optional
power survey completed all 16 reads. A delayed worker then powered slot 3,
read GC02M1 ID `0x02e0` on CCI1/M0 and restored its GPIO, clock, PM8008J and
SE5 state with a zero cleanup mask. This verifies the control bus only.
The other three IDs below remain expectations from the stock module files.

| Slot | Sensor | CCI/master | PHY | 7-bit SID | ID register | Expected ID | Modes |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 0 | OV64B40 | 0/1 | 2 | 0x10 | 0x300a | 0x5664 | 8 |
| 1 | S5K3P9SP04 | 0/0 | 3 | 0x10 | 0x0000 | 0x3109 | 4 |
| 2 | IMX355 | 0/0 | 0 | 0x1a | 0x0016 | 0x0355 | 3 |
| 3 | GC02M1 | 1/0 | 1 | 0x37 | 0x00f0 | 0x02e0 | 1 |

The decoder follows QTI Parameter Parser 3.4 records and checks each module
against the live DTS and its recorded digest. It retains wire widths, delays,
stream controls and non-scalar operations. The GC02M1 host transaction tests
use the 201 register pairs from the local vendor module. The physical
probe requires resident USB on CPU1, MARBLE_CAMERA_POWER_SURVEY=1 and
`marble-camera-id-probe=1`. Mode 2 also requires MARBLE_GC02M1_INIT to name
the digest-pinned 402-byte vendor table. It programs standby settings only,
reads the stream-off bit, verifies the 1600×1200 window on page 1, returns
to page 0 and checks the chip ID again before powering down. This diagnostic
does not register a camera stream or arm DMA.

On system41 the physical GC02M1 acknowledged 201 writes. Register 0x3e
read back zero and registers 0x95–0x98 on page 1 returned 04 b0 06 40
(height 1200, width 1600). The final ID was 0x02e0. The cleanup mask was
zero. No image was captured.

The 24B119 kernelcache contains IOUSBHostFamily, but the current 43-entry
prelink closure omits it. The two stock APFS inventories contained no
UVCAssistant.systemextension under that name. The local applecamerad and
dietapplecamerad executables reference AppleH10CamIn. The cameracaptured
launch configuration gates the capture service endpoints on a feature
flag. A virtual host controller alone has no verified iOS consumer here.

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

The host tests exercise 44 PM8008J failure points, 222 sensor transaction
failures and 209 standby transaction failures. The standby test uses the
same init.bin and is named marble_macro_standby.

## Receiver evidence

Use the separate vendor_dlkm_a EROFS image and the complete marble DTS.
The comparison checks the exact module digest and its symbol tables.

```sh
dump.erofs --cat --path=/lib/modules/camera.ko "$VENDOR_DLKM" > "$OUT/camera.ko"
python3 scripts/marble_camera_receiver.py "$OUT/camera.ko" "$DTS" > "$OUT/receiver.json"
```

The stock mode uses one D-PHY lane on CSIPHY1, VC0, CSI-2 data type 0x2b
and 1600×1200 RAW10. The PHY is v2.1.3. CSID and IFE Lite 680_110 share
the physical base 0x0acc6000. The VFE top starts at offset 0x1000,
so the first write master is at 0x1400 relative to that shared window.
The CSID CSI2 and VFE top tables match the corresponding 780 tables in
the same vendor module. The common CSID, RDI0 and VFE bus tables differ
in 8, 3 and 68 words respectively. These counts compare raw structure
words, including fields other than register offsets.

The full DTS lists eight IFE/SFE stream specifiers. Verify actual stream
ownership, mapped buffer bounds, PHY rails, clock state and receiver
interrupts before DMA. The [Sheng driver](https://github.com/UniXNU/QcomCamera/tree/e84684dd850a3c9e4bd5dd3c1ed680af861c92af)
uses Titan 780 and a macOS virtual UVC adapter. The iOS camera path still
needs a working capture pipeline and a service adapter.

Board references include `firmware/inputs/marble_live.dts`, the stock camera
modules and the [MiCode marble kernel](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/tree/marble-s-oss)
drivers for Cape pinctrl, camcc-waipio and PM8008.

## Clock table and preview processing

The stock camcc-waipio module shares a frequency table across the PHY
timers, and another between IFE Lite and its CSID. Decode the original
module and compare parent mappings, branch offsets and enable masks.

```sh
dump.erofs --cat --path=/lib/modules/camcc-waipio.ko "$VENDOR_DLKM" > "$OUT/camcc-waipio.ko"
python3 scripts/marble_camera_clocks.py "$OUT/camcc-waipio.ko" > "$OUT/clocks.json"
```

The DTS CSIPHY1 analog supply phandles resolve to ldob5 and ldoc10.
MarbleWifi and MarbleUsb already request those rails at 880 and 1200 mV.
A camera power-down must preserve the existing votes. The offline clock
inventory does not demonstrate live PLL lock or interconnect ownership.

The optional preview adapter uses the unmodified QcomCamera ISP at
`e84684dd850a3c9e4bd5dd3c1ed680af861c92af`. Set QCAM to that checkout.
The test constructs synthetic 1600×1200 packed RAW10 with padded rows.
It checks that incomplete frames, receiver errors, overlap and bounds
fail before any output is touched. A successful NV12 conversion produces
800×600 pixels. The actual Bayer order needs a physical test chart.

```sh
clang -std=c11 -O2 -fsanitize=address,undefined -I "$QCAM/include" \
  -c "$QCAM/src/QcomCamIsp.c" -o "$OUT/isp.o"
clang++ -std=c++17 -O2 -fsanitize=address,undefined -I "$QCAM/include" \
  package/tests/marble_macro_frame.cpp "$OUT/isp.o" -o "$OUT/isp-host"
"$OUT/isp-host"
```

## PHY selection and clock readback

The stock driver selects the D-PHY table by the receiver node's compatible
string. In the pinned module, the checks in cam_csiphy_parse_dt_info are
at .text offsets 0x1237a4 and 0x1238dc. Both variants have 23 active entries
per lane block. The numbers of differing entries are 4, 3, 4, 4 and 4.
The macro and ultrawide use generic v2.1.3 on PHY1 and PHY0. The main
and front sensors use v2.1.3-m16t on PHY2 and PHY3.

The [CamX schema](https://github.com/bjzhou/CamxChi/blob/9f17f1b568626b393e785b369c5dc94543774d7a/chi-cdk/api/sensor/camxsensordriver.xsd)
identifies the output clock and settle field. The GC02M1 stock mode reports
67.2 MHz, lane assignment 0, one D-PHY lane and settleTimeNs 24.
Using the [CamX rate calculation](https://github.com/bjzhou/CamxChi/blob/9f17f1b568626b393e785b369c5dc94543774d7a/camx/src/core/camximagesensordata.cpp#L2680-L2712)
gives 672 Mbit/s before any override. The settle field requires conversion
by the target driver. It is unsafe to use 24 as a raw register value.

The optional standby probe snapshots CAMCC only after checking MCLK0
and the powered domain. The last 19 words of marble_camera_power contain a
version marker, PLL0 mode, opmode, L, alpha, user control, seven branches,
four source configurations, domain status and the repeated mode word.
A changed mode or lost power invalidates the sample. The mode 2 survey makes no
receiver writes. Inspect the snapshot and paired CPU readings with

```sh
python3 scripts/tests/check_marble_receiver_readback.py
python3 scripts/marble_receiver_readback.py "$RUN"
```

The eight IFE/SFE stream specifiers cover one masked SID family
(0x800 with mask 0x460). Eight separate matching entries would overlap.
The board allocator test rejects an existing owner of any family member.
It models a separate audio stream and checks that planning issues zero
writes. The IOVA pool in the DTS is [0x100000, 0xfff00000). This does
not allocate an IOVA, prove ownership or establish a live DMA mapping.

```sh
clang -std=c11 -O2 -fsanitize=address,undefined package/MarbleAppsSmmu.c \
  package/tests/marble_camera_streams.c -o "$OUT/streams"
"$OUT/streams"
```

system43 read PLL0 MODE 0x100, OPMODE 0, L 0, ALPHA 0 and USER_CTL 1
with the sensor in verified standby. All seven branches were stopped.
All four source configuration words were zero. The clock tree needs
explicit setup and ownership before receiving a frame. Reading the
sensor is possible with MCLK0 sourced directly from the 19.2 MHz XO.

## Cold PLL0 test on the host

The readback 0x100 has PCAL_NOT_DONE set. The Cape correction in
[camcc-waipio.c](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/blob/marble-s-oss/drivers/clk/qcom/camcc-waipio.c#L3422-L3447)
selects Lucid OLE, whose clock operations alias the Evo implementation.
The [prepare path](https://github.com/MiCode/Xiaomi_Kernel_OpenSource/blob/marble-s-oss/drivers/clk/qcom/clk-alpha-pll.c#L3151-L3210)
requires an adequate voltage vote during calibration. The 1.2 GHz main
output falls in the Cape VDD_LOW_L1 band. The test uses the corresponding
MXC SVS_L1 virtual level 192. An ARC index must come from the board's
command database. Other clock and rail requirements remain independent.

MarbleReceiverPll.h models cold calibration, a return to standby, normal
lock, output gating and restoration. The host test injects a lost write
at each of the 34 write positions and checks retry after a failed restore.
The hardware calibration status is read-only and may legitimately change.
The simulator cannot establish clock ownership or voltage on the device.
Device probes 3 and 4 below use this helper when their guards pass.

```sh
clang++ -std=c++17 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
  package/tests/marble_receiver_pll.cpp -o "$OUT/pll"
"$OUT/pll"
```

## Receiver supply and calibration

Build the existing standby variant with MARBLE_CAMERA_RECEIVER=1 to include
the receiver probe and a shared TCS0 lock for the WCN, touch and camera
drivers. Mode 3 reads MXC and MMCX twice in alternating order. It permits a
PLL0 trial only on adequate existing requests. On system44 both pairs
were 0 and 1, which map to virtual levels 0 and 64. TCS0 reported command
status 0x10101 four times. The trial stopped at stage 7 with no PLL writes.

Mode 4 permits one additional operation on DRV 0x20700. If the repeat
readings match system44, the clock tree is idle and a third MXC read is
zero, it requests MXC index 2 (virtual level 192). The code verifies
both requests again before PLL calibration. On exit it disables the PLL,
restores its configuration, checks for ownership changes and releases
only its own MXC request. A failed PLL restore prevents a voltage drop.
The observer treats a nonzero sensor cleanup mask as a recovery event.
There are no writes to the MMCX or PHY supplies in this trial.

The [Sheng power sequence](https://github.com/UniXNU/QcomCamera/blob/e84684dd850a3c9e4bd5dd3c1ed680af861c92af/src/QcomCamHw.c#L163-L229)
also resolves the board's ARC levels from CMD DB. Its SM8550 regulators,
index table and interconnect votes differ from Marble's.

```sh
clang -std=c11 -fsanitize=undefined -c package/QcomRpmh.c -o "$OUT/rpmh.o"
for test in camera_arc receiver_clocks receiver_pll; do
  clang++ -std=c++17 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
    "package/tests/marble_$test.cpp" "$OUT/rpmh.o" -o "$OUT/$test" && "$OUT/$test"
done
python3 scripts/tests/check_marble_camera_arc_result.py
python3 scripts/marble_camera_arc_result.py "$RUN"
```

The host test for MarbleReceiverClocks.h exercises four
400 MHz root clocks, seven branches, timeout paths and 46 individual
write faults. It assumes all shared consumers have already been excluded.
Do not enable it based solely on a successful PLL test.

The system45 device trial reached stage 10. The observed MXC/MMCX indices
were 0/1, then 2/1, then 0/1. Both write status words were 0x10101.
PLL0 reported MODE 0xe0000005, OPMODE 1, L 0x4444003e, ALPHA 0x8000
and USER_CTL 0x8407. After restore MODE was 0x100 and OPMODE was zero.
All four root commands were 0x80000000 before the trial. The GC02M1
cleanup mask was zero. This verifies the parent PLL without a stream.

## Stock D-PHY timing conversion

In the pinned camera.qcom.so, both resolution paths at 0xd9a818 and
0xde33d4 multiply the settle field by 200000000 using a 64-bit result.
For this mode the intermediate value is 4800000000, which exceeds 32 bits.
In camera.ko, cam_csiphy_config_dev at 0x1261f8–0x126234 uses the high
half of the product with 0xabcc77118461cefd followed by a 27-bit shift.
The low and high bytes are 24 and 0. The type 2 and 3 dispatch entries
select those bytes. cam_csiphy_get_lane_enable selects 0x81 for D-PHY
lane 0. The [Sheng calculation](https://github.com/UniXNU/QcomCamera/blob/e84684dd850a3c9e4bd5dd3c1ed680af861c92af/src/QcomCamCsiphy.c#L52-L61)
would yield 31 for 336 MHz link and 400 MHz timer clocks. Use the stock
Marble conversion for the first test. Neither result proves reception.

```sh
dump.erofs --cat --path=/lib64/hw/camera.qcom.so "$VENDOR" > "$OUT/camera.qcom.so"
python3 scripts/marble_camera_phy.py "$OUT/camera.qcom.so" "$OUT/camera.ko" "$OUT/modes.json"
python3 scripts/tests/check_marble_camera_phy.py
```

For this exact sensor module the MIPI flags list is empty, laneAssign is
zero and combo mode is off. The vendor command parser masks flag bit 1
at 0x1254fc. In the D-PHY loop the type 7 write is conditional on that
flag at 0x126344. Type 4 skips the write. The resulting common and lane
table contains 91 records of four bytes each (little-endian offset,
value, delay in microseconds). Its SHA-256 is
`200b336ea33d9391ba4c274d2bf2f0b18f4d16200e0822ffd642cc1df804ad53`.
This local table excludes reset and interrupt operations. It cannot
start a stream on its own.

```sh
python3 scripts/marble_camera_phy.py "$OUT/camera.qcom.so" "$OUT/camera.ko" "$OUT/modes.json" \
  --macro "$MODULES/com.qti.sensormodule.marble_ofilm_gc02m1_macro_i.bin" \
  --lanes-out "$OUT/phy-lanes.bin"
```

## Root-only trial on system46

Mode 5 reads the shared PHY supply requests and checks the six other
CPHY consumers, then exercises four RCGs with every downstream branch
still gated. The four configuration words read back 0x105, 0x301, 0x301
and 0x301 before returning to zero. All command words returned to
0x80000000. The GC02M1 cleanup bitmap was zero. These are register
readbacks, without a downstream frequency measurement.

The two VRM replies repeated exactly. Using the [Linux VRM masks](https://github.com/torvalds/linux/blob/master/drivers/regulator/qcom-rpmh-regulator.c#L57-L65),
ldob5 and ldoc10 reported enabled requests for 880 and 1200 mV. These
are AP requests. No physical voltage was measured and no shared supply
was changed. The CPAS AHB, fast AHB and CAMNOC AXI branches remained off.

## Receiver branches on system47

Mode 6 checks both PHY requests against the system46 readings before
acquiring the roots. It keeps the other six CPHY users gated and rejects
a changed slow AHB configuration. The root lease checks the power domain,
MCLK0, PLL, votes and other users during release. Checking its own gates
for an off state at this point would prevent their release.

With the seven gates enabled, all four root commands read zero.
Timer, PHY1, IFE Lite AHB, CSID, CPHY, core and CPAS IFE Lite read
1, 1, 1, 0x221, 1, 0x221 and 1 respectively. Their restored words
matched the original survey in hardware order. All four root commands
returned to 0x80000000, their configurations returned to zero and PLL0
and MXC returned to their initial states. Sensor cleanup reported zero.
No CSIPHY, CPAS, CSID, IFE or SMMU register was programmed.

The separate CPAS clock list in the stock DTS calls for slow AHB,
fast AHB and CAMNOC AXI at 80, 100 and 300 MHz for low SVS. The pinned
camcc-waipio.ko yields mux/HID configurations 0x20e, 0x20b and 0x203.
The existing slow AHB command read zero and has shared consumers.
Preserve its current state until all users have been accounted for.

## Write-master addressing and single-frame memory

[Sheng VFE780](https://github.com/UniXNU/QcomCamera/blob/e84684dd850a3c9e4bd5dd3c1ed680af861c92af/src/QcomCamVfe.c#L9-L25)
shifts the image address right by eight. In the Marble module the value
depends on the camera SMMU node's `expanded_memory` property. Both the
board and live DTS omit it. The driver looks up the property at 0x3b0fc
and stores its presence at iommu_cb_set + 0x94. The direct write at
0x9c2f4 and the queued value at 0x9d53c both take the unshifted 32-bit
IOVA path. The receiver script checks both paths and the relocations
against the pinned module. This does not establish the frame increment
or the actual transfer format on physical hardware.

MarbleMacroBuffer.h describes one frame for the existing ArmSmmu4K
builder. It requires separate storage for the tables, a 2 MiB aligned
IOVA with room for guard pages, and dedicated 16 KiB aligned backing.
The 2000-byte pitch needs 586 device pages and the 2048-byte alternative
needs 600. The host test builds four pages of tables per layout, audits
every slot and detects 4096 individual descriptor mutations. The tables
use synthetic physical labels. No context or stream is activated.

```sh
kit=ios27/sources/ArmSmmu4K
clang -std=c11 -Wall -Wextra -Werror -O2 -fsanitize=address,undefined -I"$kit" \
  "$kit"/ArmSmmu4K{,Context,Program,Audit,TableMemory}.c \
  package/tests/marble_macro_buffer.c -o "$OUT/raw-buffer"
"$OUT/raw-buffer"
clang -std=c11 -Wall -Wextra -Werror -O2 -fsanitize=address,undefined \
  package/MarbleAppsSmmu.c package/tests/marble_camera_streams.c -o "$OUT/raw-streams"
"$OUT/raw-streams"
```

## Fabric clock trial on system48

Mode 7 checks twelve other slow and fast AHB consumers before using
the existing receiver lease. The fast AHB and CAMNOC AXI root commands
read zero with configuration 0x20b and 0x203. CPAS AHB, CPAS fast AHB
and CAMNOC AXI branches read 0x221. After release, their values were
0x80000220, the two commands were 0x80000000 and both configurations
were zero. The slow AHB and CORE_AHB snapshots were unchanged. The
seven receiver branches and PLL0 also passed their rollback checks.

The GCC camera AHB, HF AXI, SF AXI and XO snapshots before and after
were 1, 0x80000110, 0x80000110 and 1. Both AXI branches were off.
CAMNOC DCD XO was also off. This verifies CAMCC clock state only.
It does not prove an accessible CPAS register window or a DMA path.

## First acquire and CSIPHY 2.1.3 reset selection

The pinned module stores the first acquire's phase byte at
`g_csiphy[cell]+8` (text 0x128bd0 through 0x128bf4, stride 40).
The diagnostic at 0x12a088 identifies that byte as `is_3phase`.
The slot copy at 0x128b4c uses the same byte. For the single GC02M1
D-PHY mode, the phase and both combo flags are zero.

Reset entry uses two records. Configuration processes the common,
lane and IRQ tables before the reset exit dispatch at 0x12960c.
The halfword table at rodata 0x74d26 dispatches types 5, 6 and 8
to 0x129678, 0x1296a0 and 0x1296d0. Only type 5 applies here.
It writes 2 to offset 0x1000 with no additional delay. The driver
leaves the loop after the selected write. Replaying the entire exit
table would program two other modes. The offline `--macro` check
reports the selection without issuing any register writes.

## Read-only IFE stream survey on system49

Mode 8 waits for camera cleanup and clock restoration. It scans global
stream match registers twice in opposite directions per observation
and repeats the survey after 50 ms. The device reported control
0x260406 and IDs 0x4c017e71, 0x6000004b and 0x5111. Both observations
had 113 entries, 10 valid and zero matches overlapping the eight
stream IDs covered by 0x800/0x460. The additional host samples are
copies of those two observations.

The survey never selects a context bank. It cannot reserve a stream
or prove that a later mapping is safe. A future owner must serialize
with other clients and recheck the stream table at acquisition.

## IFE Lite write traffic and GCC branch evidence

The stock vendor boot ramdisk contains `gcc-waipio.ko`,
`clk-qcom.ko` and `qnoc-waipio.ko`. The complete board tree places
the ife3 through ife7 raw write clients under level1-ifelite. Their
parents lead through level2-rt0-wr to level3-rt0-rd-wr-sum and
`cam_hf_0`. The ELF node links and BCM membership pointers give
the following path.

| Node | ID | BCM membership |
| --- | ---: | --- |
| qnm_camnoc_hf | 16 | MM1 |
| qns_mem_noc_hf | 566 | MM0 |
| qnm_mnoc_hf | 26 | |
| qns_llcc | 565 | SH0 |
| llcc_mc | 3 | |
| ebi | 512 | ACV and MC0 |

```sh
python3 scripts/tests/check_marble_camera_interconnect.py
python3 scripts/marble_camera_interconnect.py "$MODULES/qnoc-waipio.ko" \
  "$MODULES/gcc-waipio.ko" firmware/source/Resources/DTBs/marble.dts
```

[QcomCamera's rail setup](https://github.com/UniXNU/QcomCamera/blob/e84684dd850a3c9e4bd5dd3c1ed680af861c92af/src/QcomCamHw.c#L180-L187)
issues CN0, MM0 and MM1 votes on Sheng. Marble also has shared
display, cache and memory clients. Membership alone cannot determine
which votes are needed or authorize replacing another client's vote.

The GCC branch structures at data offsets 0xc68 and 0xd10 select
0x36010 and 0x36018. Both have enable mask 1, HWCG bit 1 and halt
policy 3. In clk-qcom the enable and disable paths at 0xef30 and
0xf198 call the regmap helpers, then skip the halt test for that
policy. Mode 9 distinguishes a latched enable request from an observed
running clock. The trial requires the original 0x80000110 state and
restores the branches in reverse order after releasing CAMCC.

System50 observed both GCC branches at 0x111 with the receiver
clocks enabled. Each returned to 0x80000110. The two stream-table
surveys again found no overlap. The 38 completed standby records
retained the same result. The sensor never entered streaming mode.
No CPAS, PHY, SMMU or BCM programming was performed.
