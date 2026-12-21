#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# No phone needed. Optional stock files and generated headers stay in scratch.
set -euo pipefail
cd "$(dirname "$0")/../.."
out=$(mktemp -d "${TMPDIR:-/tmp}/marble-camera.XXXXXXXX")
trap 'rm -rf "$out"' EXIT
export PYTHONDONTWRITEBYTECODE=1
py=${PYTHON:-python3}
kit=ios27/sources/ArmSmmu4K
opts=(-Wall -Wextra -Werror -O2 -fsanitize=address,undefined -I"$kit" -I"$out")
cc() { xcrun --sdk macosx clang -std=c11 "${opts[@]}" "$@"; }
cxx() { xcrun --sdk macosx clang++ -std=c++17 "${opts[@]}" "$@"; }
for test in camera_arc_result camera_bcm camera_capabilities camera_interconnect camera_phy receiver_readback; do
    "$py" "scripts/tests/check_marble_$test.py"
done
cc -c package/GeniI2c.c -o "$out/geni.o"
cc -c package/QcomRpmh.c -o "$out/rpmh.o"
for test in camera_arc camera_axi camera_bcm camera_hardware camera_power_survey camera_rails camera_stream_plan camera_survey fabric_clocks frame_queue ife_survey macro_clock macro_id macro_pins macro_wire receiver_clocks receiver_pll receiver_survey; do
    cxx "package/tests/marble_$test.cpp" "$out/geni.o" "$out/rpmh.o" -o "$out/test"
    "$out/test"
done
cc package/MarbleAppsSmmu.c package/tests/marble_camera_streams.c -o "$out/streams"
"$out/streams"
cc "$kit"/ArmSmmu4K{,Context,Program}.c package/MarbleAppsSmmu.c package/tests/marble_raw_translation.c -o "$out/translation"
"$out/translation"
cc "$kit"/ArmSmmu4K{,Context,Program,Audit,TableMemory}.c package/tests/marble_macro_buffer.c -o "$out/buffer"
"$out/buffer"
if [[ $# == 0 ]]; then
    echo "Skipping stock-input tests. Supply profiles.json, module directory, PHY lanes and camera.ko to include them."
    exit 0
fi
[[ $# == 4 ]] || { echo "Expected four stock inputs" >&2; exit 2; }
"$py" scripts/tests/check_marble_camera_modes.py "$1" "$2"
"$py" scripts/marble_camera_modes.py "$1" "$2" "$out/modes.json" --macro-init "$out/macro.bin"
"$py" scripts/marble_camera_modules.py "$out/modes.json" "$4" > "$out/MarbleModuleData.inc"
"$py" scripts/marble_camera_csid_metadata.py "$4" --output "$out/metadata.json"
"$py" scripts/tests/check_marble_camera_csid_metadata.py "$out/metadata.json"
cc -c "$kit/ArmSmmu4K.c" -o "$out/pages.o"
cxx package/tests/marble_camera_modules.cpp "$out/pages.o" -o "$out/modules"
"$out/modules"
for test in gc02m1 macro_standby; do
    cxx "package/tests/marble_$test.cpp" -o "$out/test"
    "$out/test" "$out/macro.bin"
done
cxx package/tests/marble_raw_capture.cpp -o "$out/test"
"$out/test" "$3"
