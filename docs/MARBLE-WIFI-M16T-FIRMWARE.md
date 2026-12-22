# Marble (`m16t`) WCN6855 5 GHz Wi-Fi & Factory Antenna Firmware

This repository does **not** redistribute proprietary Qualcomm or Xiaomi
firmware blobs. `profiles/wifi-wcn6855-hw21.json` currently pins the generic
Endless OS `WCN6855/hw2.0` distribution (`amss.bin` `4988928` B, `regdb.bin`
`24310` B, `board-2.bin` `7237392` B, `m3.bin` `266684` B).

## Root Cause

On Xiaomi Redmi Note 12 Turbo / POCO F5 (`marble` / `m16t`, WCN6855 hw2.1,
`17cb:1103`, subsystem `17cb:0108`):

- The generic Endless OS `WCN6855/hw2.0` firmware uses an older `HSP.1.1`
  firmware image and a mismatched generic board data file (BDF).
- Xiaomi's factory `NON-HLOS.bin` ships the `WLAN.HSP.2.0.c2` quartet tuned
  for the `m16t` RF front-end and antenna layout (`amss20.bin`, `m3.bin`,
  `regdb_xiaomi.bin`, and `bd_m16t.elf`).
- Replacing the generic quartet with the device's own `m16t` quartet eliminates
  the RF/antenna mismatch and brings 5 GHz RSSI and scan visibility back to
  expected levels.

## Reference Digests (Not Redistributed)

Observed from the tested `marble` `m16t` quartet packaged under
`firmware/ath11k/WCN6855/hw2.1/`:

| Runtime file | Source in `NON-HLOS.bin` | Bytes | SHA-256 |
| --- | --- | ---: | --- |
| `amss.bin` | `amss20.bin` | 5296128 | `903c378a972b4294fef5c926e34c2cfb03eb042f6a1e38101f0073b33792df86` |
| `m3.bin` | `m3.bin` | 266684 | `ad234ac8879e29a113893b87dc90335cff8eb89717580d5a06a49e7b9e322ed7` |
| `regdb.bin` | `regdb_xiaomi.bin` | 24278 | `b7647cde6c6b157c11d2ed54f4da74abce653a3d70456e52665292369e560588` |
| `board-2.bin` | repacked with `bd_m16t.elf` + `regdb_xiaomi.bin` | 7237012 | `eb9f9c147d64b72277175dbbdf71938cc5601991a0c2cb74e115fd9bc0bfcb6a` |

Inside `board-2.bin` (`QCA-ATH11K-BOARD`, 119 `BOARD_IE_BOARD` + 3
`BOARD_IE_REGDB` = 122 top-level TLVs):

- `bus=pci,vendor=17cb,device=1103,subsystem-vendor=17cb,subsystem-device=0108,qmi-chip-id=18,qmi-board-id=255` -> `bd_m16t.elf` (`59868` B, SHA-256 prefix `7230acb9964107a4`)
- `bus=pci,vendor=17cb,device=1103,subsystem-vendor=17cb,subsystem-device=0108,qmi-chip-id=2,qmi-board-id=255` -> `bd_m16t.elf` (`59868` B, SHA-256 prefix `7230acb9964107a4`)
- `bus=pci` (`BOARD_IE_REGDB`) -> `regdb_xiaomi.bin` (`24278` B, SHA-256 `b7647cde6c6b157c11d2ed54f4da74abce653a3d70456e52665292369e560588`)

## Usage

Inspect an existing `board-2.bin`:

```sh
python3 scripts/prepare_marble_m16t_wifi_fw.py inspect /path/to/board-2.bin
```

Build a staged quartet from files extracted from your own `NON-HLOS.bin`
(preserving unrelated entries from a base `board-2.bin` when `--base-board` is
provided):

```sh
python3 scripts/prepare_marble_m16t_wifi_fw.py build \
  --base-board /path/to/generic/board-2.bin \
  --bdf /path/to/bd_m16t.elf \
  --regdb /path/to/regdb_xiaomi.bin \
  --amss /path/to/amss20.bin \
  --m3 /path/to/m3.bin \
  --out /path/to/staged/WCN6855/hw2.1
```

Validate a staged directory (optionally with `--strict-hashes`):

```sh
python3 scripts/prepare_marble_m16t_wifi_fw.py verify-dir \
  /path/to/staged/WCN6855/hw2.1 --strict-hashes
```

## Hardware Verification

Measured on `marble` (SM7475, WCN6855 hw2.1, iOS 27.2 `24B119`):

- Before (generic Endless OS quartet, `system118`): weak 5 GHz reception (10
  observations, `-78 dBm` peak).
- After (`m16t` quartet, `system119`–`system125`): 42–56 observations, peak
  `-21 dBm`, throughput up to `650 Mbps` on 5 GHz, and no QMI `-110` timeouts.
