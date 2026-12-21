#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Synthetic QMI only. Does not open USB, require an IPSW or use a SIM.
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d "${TMPDIR:-/tmp}/marble-radio.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT
q=$(PYTHONPATH=scripts python3 -B -c 'from marble_xigua import qcom_source; print(qcom_source())')
PYTHONPATH=scripts python3 -B - "$q" "$tmp" <<'PY'
import sys
from pathlib import Path
from marble_xigua import prepare_bridge
prepare_bridge(*map(Path,sys.argv[1:]))
PY
for name in reinsert bearer_recovery carrier_bridge sim_slots nas_bridge early_media ims_bearer voice_attempt; do
  "${CXX:-clang++}" -std=c++17 -fsanitize=address,undefined -fno-omit-frame-pointer \
    -Ipackage -I"$tmp" -I"$tmp/marble-xigua" -I"$q/baseband" -I"$q/ipa" \
    "scripts/test_marble_$name.cpp" -o "$tmp/$name"
  "$tmp/$name"
done
for mode in verify dual tray; do "$tmp/ims_bearer" "$mode"; done
