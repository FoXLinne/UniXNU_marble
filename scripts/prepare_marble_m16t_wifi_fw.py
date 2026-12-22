#!/usr/bin/env python3
"""Inspect, verify, and build the Marble (m16t) WCN6855 ath11k firmware quartet.

This script contains NO proprietary firmware binaries. Supply files extracted
from the device's own Xiaomi NON-HLOS.bin partition (and optionally a base
QCA-ATH11K-BOARD board-2.bin to preserve unrelated PCI board entries).

Target layout expected by package/MarbleWifiFirmware.c:
  firmware/ath11k/WCN6855/hw2.1/amss.bin
  firmware/ath11k/WCN6855/hw2.1/m3.bin
  firmware/ath11k/WCN6855/hw2.1/regdb.bin
  firmware/ath11k/WCN6855/hw2.1/board-2.bin
"""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys

BOARD2_MAGIC = b"QCA-ATH11K-BOARD"
BOARD_IE_BOARD = 0
BOARD_IE_REGDB = 1
BOARD_IE_ID = 0
BOARD_IE_DATA = 1

MARBLE_TARGET_BOARD_IDS = (
    "bus=pci,vendor=17cb,device=1103,subsystem-vendor=17cb,"
    "subsystem-device=0108,qmi-chip-id=18,qmi-board-id=255",
    "bus=pci,vendor=17cb,device=1103,subsystem-vendor=17cb,"
    "subsystem-device=0108,qmi-chip-id=2,qmi-board-id=255",
)
MARBLE_TARGET_REGDB_ID = "bus=pci"

# Known-good SHA-256 digests observed from the Xiaomi marble (m16t) OS3.0/HSP.2.0
# quartet tested on hardware (WCN6855 hw2.1).
REFERENCE_QUARTET = {
    "amss.bin": {
        "bytes": 5296128,
        "sha256": "903c378a972b4294fef5c926e34c2cfb03eb042f6a1e38101f0073b33792df86",
        "source_name": "amss20.bin",
    },
    "m3.bin": {
        "bytes": 266684,
        "sha256": "ad234ac8879e29a113893b87dc90335cff8eb89717580d5a06a49e7b9e322ed7",
        "source_name": "m3.bin",
    },
    "regdb.bin": {
        "bytes": 24278,
        "sha256": "b7647cde6c6b157c11d2ed54f4da74abce653a3d70456e52665292369e560588",
        "source_name": "regdb_xiaomi.bin",
    },
    "board-2.bin": {
        "bytes": 7237012,
        "sha256": "eb9f9c147d64b72277175dbbdf71938cc5601991a0c2cb74e115fd9bc0bfcb6a",
        "bdf_bytes": 59868,
        "bdf_sha256_prefix": "7230acb9964107a4",
        "source_name": "bd_m16t.elf (injected into 0108/18/255 & 0108/2/255)",
    },
}


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def align4(length: int) -> int:
    return (length + 3) & ~3


def pad4(data: bytes, fill: bytes = b"m") -> bytes:
    """Pad to a 4-byte boundary using ath11k-bdencoder's 'm' fill byte."""
    rem = (-len(data)) & 3
    return data + (fill * rem)


def encode_tlv(ie_type: int, payload: bytes) -> bytes:
    return struct.pack("<II", ie_type, len(payload)) + pad4(payload)


def parse_sub_tlvs(chunk: bytes) -> list[tuple[int, bytes]]:
    items: list[tuple[int, bytes]] = []
    pos = 0
    while pos + 8 <= len(chunk):
        ie_type, ie_len = struct.unpack_from("<II", chunk, pos)
        pos += 8
        if pos + ie_len > len(chunk):
            raise ValueError(
                f"truncated sub-TLV at offset {pos - 8}: type={ie_type} len={ie_len}"
            )
        items.append((ie_type, chunk[pos : pos + ie_len]))
        pos += align4(ie_len)
    if pos != len(chunk):
        raise ValueError(f"trailing bytes in sub-TLV container: {pos} != {len(chunk)}")
    return items


def parse_board2(blob: bytes) -> list[tuple[int, list[tuple[int, bytes]]]]:
    if len(blob) < 20 or not blob.startswith(BOARD2_MAGIC + b"\x00"):
        raise ValueError("invalid QCA-ATH11K-BOARD header magic")
    nul = blob.index(b"\x00")
    pos = align4(nul + 1)
    entries: list[tuple[int, list[tuple[int, bytes]]]] = []
    while pos + 8 <= len(blob):
        ie_type, ie_len = struct.unpack_from("<II", blob, pos)
        pos += 8
        if pos + ie_len > len(blob):
            raise ValueError(
                f"truncated top-level TLV at offset {pos - 8}: type={ie_type} len={ie_len}"
            )
        sub_tlvs = parse_sub_tlvs(blob[pos : pos + ie_len])
        entries.append((ie_type, sub_tlvs))
        pos += align4(ie_len)
    if pos != len(blob):
        raise ValueError(f"trailing bytes in board-2.bin: {pos} != {len(blob)}")
    return entries


def extract_id_and_data(sub_tlvs: list[tuple[int, bytes]]) -> tuple[str | None, bytes | None]:
    name: str | None = None
    data: bytes | None = None
    for st, sv in sub_tlvs:
        if st == BOARD_IE_ID:
            name = sv.rstrip(b"\x00").decode("utf-8", "replace")
        elif st == BOARD_IE_DATA:
            data = sv
    return name, data


def encode_board2(entries: list[tuple[int, list[tuple[int, bytes]]]]) -> bytes:
    out = bytearray(pad4(BOARD2_MAGIC + b"\x00"))
    for ie_type, sub_tlvs in entries:
        body = bytearray()
        for st, sv in sub_tlvs:
            body += encode_tlv(st, sv)
        out += encode_tlv(ie_type, bytes(body))
    return bytes(out)


def replace_or_append_entries(
    base_entries: list[tuple[int, list[tuple[int, bytes]]]],
    bdf_data: bytes,
    regdb_data: bytes,
) -> tuple[list[tuple[int, list[tuple[int, bytes]]]], dict[str, int]]:
    updated: list[tuple[int, list[tuple[int, bytes]]]] = []
    seen_boards: set[str] = set()
    seen_regdb = False
    replaced_boards = 0
    replaced_regdb = 0

    for ie_type, sub_tlvs in base_entries:
        name, _ = extract_id_and_data(sub_tlvs)
        if ie_type == BOARD_IE_BOARD and name in MARBLE_TARGET_BOARD_IDS:
            new_subs = [
                (st, bdf_data if st == BOARD_IE_DATA else sv) for st, sv in sub_tlvs
            ]
            if not any(st == BOARD_IE_DATA for st, _ in new_subs):
                new_subs.append((BOARD_IE_DATA, bdf_data))
            updated.append((ie_type, new_subs))
            seen_boards.add(name)
            replaced_boards += 1
        elif ie_type == BOARD_IE_REGDB and name == MARBLE_TARGET_REGDB_ID:
            new_subs = [
                (st, regdb_data if st == BOARD_IE_DATA else sv) for st, sv in sub_tlvs
            ]
            if not any(st == BOARD_IE_DATA for st, _ in new_subs):
                new_subs.append((BOARD_IE_DATA, regdb_data))
            updated.append((ie_type, new_subs))
            seen_regdb = True
            replaced_regdb += 1
        else:
            updated.append((ie_type, sub_tlvs))

    added_boards = 0
    for target in MARBLE_TARGET_BOARD_IDS:
        if target not in seen_boards:
            updated.append(
                (BOARD_IE_BOARD, [(BOARD_IE_ID, target.encode("utf-8") + b"\x00"), (BOARD_IE_DATA, bdf_data)])
            )
            added_boards += 1

    added_regdb = 0
    if not seen_regdb:
        updated.append(
            (BOARD_IE_REGDB, [(BOARD_IE_ID, MARBLE_TARGET_REGDB_ID.encode("utf-8") + b"\x00"), (BOARD_IE_DATA, regdb_data)])
        )
        added_regdb = 1

    stats = {
        "replaced_boards": replaced_boards,
        "added_boards": added_boards,
        "replaced_regdb": replaced_regdb,
        "added_regdb": added_regdb,
        "total_entries": len(updated),
    }
    return updated, stats


def inspect_board2_blob(blob: bytes) -> dict:
    entries = parse_board2(blob)
    board_count = 0
    regdb_count = 0
    targets: dict[str, dict] = {}
    for ie_type, sub_tlvs in entries:
        name, data = extract_id_and_data(sub_tlvs)
        if ie_type == BOARD_IE_BOARD:
            board_count += 1
            if name in MARBLE_TARGET_BOARD_IDS:
                targets[name] = {
                    "type": "board",
                    "bytes": len(data) if data is not None else 0,
                    "sha256": sha256_hex(data) if data is not None else None,
                }
        elif ie_type == BOARD_IE_REGDB:
            regdb_count += 1
            if name == MARBLE_TARGET_REGDB_ID:
                targets[name] = {
                    "type": "regdb",
                    "bytes": len(data) if data is not None else 0,
                    "sha256": sha256_hex(data) if data is not None else None,
                }
    return {
        "bytes": len(blob),
        "sha256": sha256_hex(blob),
        "total_entries": len(entries),
        "board_entries": board_count,
        "regdb_entries": regdb_count,
        "marble_targets": targets,
    }


def cmd_inspect(args: argparse.Namespace) -> int:
    info = inspect_board2_blob(args.board2.read_bytes())
    print(json.dumps(info, indent=2, sort_keys=True))
    missing = [t for t in (*MARBLE_TARGET_BOARD_IDS, MARBLE_TARGET_REGDB_ID) if t not in info["marble_targets"]]
    if missing:
        print(f"ERROR: missing target entries in board-2.bin: {missing}", file=sys.stderr)
        return 1
    return 0


def cmd_verify_dir(args: argparse.Namespace) -> int:
    fw_dir: Path = args.fw_dir
    ok = True
    report: dict[str, dict] = {}
    for name, ref in REFERENCE_QUARTET.items():
        path = fw_dir / name
        if not path.is_file():
            report[name] = {"ok": False, "error": "missing"}
            ok = False
            continue
        blob = path.read_bytes()
        digest = sha256_hex(blob)
        entry: dict = {"bytes": len(blob), "sha256": digest}
        if args.strict_hashes:
            match = len(blob) == ref["bytes"] and digest == ref["sha256"]
            entry["reference_match"] = match
            if not match:
                ok = False
        if name == "board-2.bin":
            info = inspect_board2_blob(blob)
            entry["board_entries"] = info["board_entries"]
            entry["regdb_entries"] = info["regdb_entries"]
            entry["marble_targets"] = info["marble_targets"]
            missing = [
                t
                for t in (*MARBLE_TARGET_BOARD_IDS, MARBLE_TARGET_REGDB_ID)
                if t not in info["marble_targets"]
            ]
            if missing:
                entry["missing_targets"] = missing
                ok = False
            elif args.strict_hashes:
                for b_id in MARBLE_TARGET_BOARD_IDS:
                    if not info["marble_targets"][b_id]["sha256"].startswith(ref["bdf_sha256_prefix"]):
                        entry["bdf_mismatch"] = b_id
                        ok = False
        report[name] = entry
    print(json.dumps({"ok": ok, "files": report}, indent=2, sort_keys=True))
    return 0 if ok else 1


def cmd_build(args: argparse.Namespace) -> int:
    bdf_data = args.bdf.read_bytes()
    regdb_data = args.regdb.read_bytes()
    amss_data = args.amss.read_bytes()
    m3_data = args.m3.read_bytes()

    base_entries = parse_board2(args.base_board.read_bytes()) if args.base_board else []
    updated_entries, stats = replace_or_append_entries(base_entries, bdf_data, regdb_data)
    board2_blob = encode_board2(updated_entries)

    # Round-trip sanity check before writing output.
    roundtrip = inspect_board2_blob(board2_blob)
    if roundtrip["total_entries"] != stats["total_entries"]:
        raise RuntimeError("board-2.bin round-trip entry count mismatch")

    out_dir: Path = args.out
    out_dir.mkdir(parents=True, exist_ok=True)
    outputs = {
        "amss.bin": amss_data,
        "m3.bin": m3_data,
        "regdb.bin": regdb_data,
        "board-2.bin": board2_blob,
    }
    manifest = {"stats": stats, "files": {}}
    for name, data in outputs.items():
        (out_dir / name).write_bytes(data)
        manifest["files"][name] = {"bytes": len(data), "sha256": sha256_hex(data)}
    (out_dir / "manifest.json").write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")
    print(json.dumps(manifest, indent=2, sort_keys=True))
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p_inspect = sub.add_parser("inspect", help="Inspect and validate a QCA-ATH11K-BOARD board-2.bin")
    p_inspect.add_argument("board2", type=Path)
    p_inspect.set_defaults(func=cmd_inspect)

    p_verify = sub.add_parser("verify-dir", help="Validate a directory containing the 4 WCN6855 firmware files")
    p_verify.add_argument("fw_dir", type=Path)
    p_verify.add_argument(
        "--strict-hashes",
        action="store_true",
        help="Require exact byte-size and SHA-256 match against the tested marble m16t quartet",
    )
    p_verify.set_defaults(func=cmd_verify_dir)

    p_build = sub.add_parser("build", help="Repack board-2.bin with marble bd_m16t.elf & regdb_xiaomi.bin and stage quartet")
    p_build.add_argument("--base-board", type=Path, help="Optional existing QCA-ATH11K-BOARD board-2.bin to patch in place")
    p_build.add_argument("--bdf", type=Path, required=True, help="Device bd_m16t.elf from Xiaomi NON-HLOS.bin")
    p_build.add_argument("--regdb", type=Path, required=True, help="Device regdb_xiaomi.bin from Xiaomi NON-HLOS.bin")
    p_build.add_argument("--amss", type=Path, required=True, help="Device amss20.bin from Xiaomi NON-HLOS.bin")
    p_build.add_argument("--m3", type=Path, required=True, help="Device m3.bin from Xiaomi NON-HLOS.bin")
    p_build.add_argument("--out", type=Path, required=True, help="Output directory for amss.bin, m3.bin, regdb.bin, board-2.bin")
    p_build.set_defaults(func=cmd_build)

    args = parser.parse_args()
    return args.func(args)


if __name__ == "__main__":
    raise SystemExit(main())
