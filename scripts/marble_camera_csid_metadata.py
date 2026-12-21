#!/usr/bin/env python3
"""Extract CSID RDI metadata and SMMU symbol facts from a vendor camera.ko.

This is deliberately an offline parser.  It does not load a module, access
MMIO, allocate an IOVA, or modify a device.  The vendor object is an ELF64
relocatable object, so section-relative symbol offsets are the stable facts
we record here.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import re
import struct
from pathlib import Path


class Elf64Relocatable:
    def __init__(self, path: Path) -> None:
        self.path = path
        self.data = path.read_bytes()
        if self.data[:4] != b"\x7fELF" or self.data[4] != 2 or self.data[5] != 1:
            raise ValueError("expected little-endian ELF64")
        self.shoff = struct.unpack_from("<Q", self.data, 40)[0]
        self.shentsize = struct.unpack_from("<H", self.data, 58)[0]
        self.shnum = struct.unpack_from("<H", self.data, 60)[0]
        self.shstrndx = struct.unpack_from("<H", self.data, 62)[0]
        self.sections = [
            struct.unpack_from(
                "<IIQQQQIIQQ", self.data, self.shoff + i * self.shentsize
            )
            for i in range(self.shnum)
        ]
        shstr = self.sections[self.shstrndx]
        self.shstr = self.data[shstr[4] : shstr[4] + shstr[5]]
        self.section_names = [self.string(self.shstr, s[0]) for s in self.sections]
        self.symtab_index = self.section_names.index(".symtab")
        self.strtab_index = self.sections[self.symtab_index][6]
        strsec = self.sections[self.strtab_index]
        self.strtab = self.data[strsec[4] : strsec[4] + strsec[5]]
        symsec = self.sections[self.symtab_index]
        self.symbols = []
        for i in range(symsec[5] // symsec[9]):
            off = symsec[4] + i * symsec[9]
            name, info, other, shndx, value, size = struct.unpack_from(
                "<IBBHQQ", self.data, off
            )
            self.symbols.append(
                {
                    "index": i,
                    "name": self.string(self.strtab, name),
                    "value": value,
                    "size": size,
                    "section": shndx,
                    "info": info,
                }
            )

    @staticmethod
    def string(blob: bytes, offset: int) -> str:
        end = blob.find(b"\0", offset)
        if end < 0:
            end = len(blob)
        return blob[offset:end].decode("utf-8", errors="replace")

    def symbol(self, name: str):
        for sym in self.symbols:
            if sym["name"] == name:
                return sym
        return None

    def symbols_starting(self, prefix: str):
        return [s for s in self.symbols if s["name"].startswith(prefix)]

    def symbol_bytes(self, sym):
        section = self.sections[sym["section"]]
        start = section[4] + sym["value"]
        return self.data[start : start + sym["size"]]

    def relocations(self, section_name: str):
        """Return (offset, type, symbol-name, addend) for a RELA section."""
        rel_index = next(
            (
                i
                for i, name in enumerate(self.section_names)
                if name == ".rela" + section_name
                or (section_name == ".text" and name.startswith(".rela.text"))
            ),
            None,
        )
        if rel_index is None:
            return []
        relsec = self.sections[rel_index]
        out = []
        for i in range(relsec[5] // relsec[9]):
            off = relsec[4] + i * relsec[9]
            r_offset, r_info, addend = struct.unpack_from("<QQq", self.data, off)
            symbol_index = r_info >> 32
            reloc_type = r_info & 0xFFFFFFFF
            name = self.symbols[symbol_index]["name"]
            out.append((r_offset, reloc_type, name, addend))
        return out


RDI_NAMES = {
    0x00: "irq_status",
    0x04: "irq_mask",
    0x08: "irq_clear",
    0x0C: "irq_set",
    0x10: "cfg0",
    0x14: "ctrl",
    0x20: "cfg1",
    0x28: "err_recovery_cfg0",
    0x40: "bytes_ping",
    0x44: "bytes_pong",
    0x58: "debug_camif1",
    0x5C: "debug_camif0",
    0x60: "hcrop",
    0x64: "vcrop",
    0x68: "pix_drop_pattern",
    0x6C: "pix_drop_period",
    0x70: "line_drop_pattern",
    0x74: "line_drop_period",
}


def decode_rdi(elf: Elf64Relocatable, sym):
    raw = elf.symbol_bytes(sym)
    if len(raw) != 0x20C or len(raw) % 4:
        raise ValueError(f"unexpected {sym['name']} size {len(raw):#x}")
    words = list(struct.unpack("<{}I".format(len(raw) // 4), raw))
    regs = words[: 0x120 // 4]
    nonzero = [x for x in regs if x]
    named = {name: regs[offset // 4] for offset, name in RDI_NAMES.items()}
    cfg0 = named["cfg0"]
    match = re.search(r"_rdi_([0-9]+)_reg_info$", sym["name"])
    if not match:
        raise ValueError(f"unexpected RDI symbol name {sym['name']}")
    rdi_index = int(match.group(1))
    return {
        "symbol": sym["name"],
        "symbol_offset": sym["value"],
        "size": sym["size"],
        "lite": "lite_780" in sym["name"],
        "rdi": rdi_index,
        "register_offsets": [
            {"table_offset": i * 4, "address": value}
            for i, value in enumerate(regs)
            if value
        ],
        "named_registers": {k: f"0x{v:03x}" for k, v in named.items()},
        "derived": {
            "rdi_register_block_base": f"0x{cfg0 - 0x500:03x}",
            "cfg0_expected_family": 0x500 + 0x100 * rdi_index,
            "nonzero_register_count": len(nonzero),
            "registers_4byte_aligned": all((x & 3) == 0 for x in nonzero),
            "registers_monotonic": all(
                a <= b for a, b in zip(nonzero, nonzero[1:])
            ),
        },
        # The tail is vendor-private metadata.  Keep it raw instead of
        # assigning guessed field names to it.
        "vendor_tail_words": {
            f"0x{0x120 + i * 4:03x}": f"0x{value:08x}"
            for i, value in enumerate(words[0x120 // 4 :])
            if value
        },
    }


def call_sites(elf: Elf64Relocatable, symbol_name: str):
    sym = elf.symbol(symbol_name)
    if not sym:
        return []
    start, end = sym["value"], sym["value"] + sym["size"]
    # AArch64 branch/call relocations are type 283 in this object.  Keep all
    # relocation types too, since it is useful when a vendor build changes the
    # relocation model.
    return [
        {"offset": f"0x{off:x}", "type": typ, "symbol": name, "addend": add}
        for off, typ, name, add in elf.relocations(".text")
        if start <= off < end and name
    ]


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("camera_ko", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    elf = Elf64Relocatable(args.camera_ko)
    rdi_syms = []
    for sym in elf.symbols:
        name = sym["name"]
        if name.startswith("cam_ife_csid_780_rdi_") or name.startswith(
            "cam_ife_csid_lite_780_rdi_"
        ):
            if name.endswith("_reg_info"):
                rdi_syms.append(sym)
    rdi_syms.sort(key=lambda s: ("lite_780" in s["name"], s["name"]))
    tables = [decode_rdi(elf, sym) for sym in rdi_syms]
    regular = [t for t in tables if not t["lite"]]
    regular_by_rdi = {t["rdi"]: t for t in regular}
    base_deltas = []
    for i in range(4):
        if i in regular_by_rdi and i + 1 in regular_by_rdi:
            a = int(regular_by_rdi[i]["named_registers"]["cfg0"], 16)
            b = int(regular_by_rdi[i + 1]["named_registers"]["cfg0"], 16)
            base_deltas.append(b - a)
    function_names = [
        "cam_ife_csid_ver2_reserve",
        "cam_ife_csid_ver2_start",
        "cam_ife_csid_ver2_stop",
        "cam_ife_csid_ver2_read",
        "cam_ife_csid_ver2_write",
        "cam_ife_csid_ver2_process_cmd$f1b94dbc6a7f9252f39e5a435a7322e3",
        "cam_smmu_reserve_buf_region",
        "cam_smmu_get_handle",
        "cam_smmu_map_user_iova",
        "cam_smmu_map_kernel_iova",
        "cam_smmu_get_iova",
        "cam_smmu_put_iova",
        "cam_smmu_unmap_user_iova",
        "cam_smmu_unmap_kernel_iova",
    ]
    functions = []
    for name in function_names:
        sym = elf.symbol(name)
        if sym:
            functions.append(
                {
                    "name": name,
                    "offset": f"0x{sym['value']:x}",
                    "size": sym["size"],
                    "call_sites": call_sites(elf, name),
                }
            )

    report = {
        "schema": "marble-camera-csid-metadata-v1",
        "source": str(args.camera_ko),
        "sha256": hashlib.sha256(elf.data).hexdigest(),
        "elf": {
            "class": 64,
            "endianness": "little",
            "section_count": elf.shnum,
            "text_section": elf.section_names.index(".text"),
            "data_section": elf.section_names.index(".data"),
            "rodata_section": elf.section_names.index(".rodata"),
        },
        "rdi_tables": tables,
        "checks": {
            "table_count": len(tables),
            "regular_rdi_count": len(regular),
            "lite_rdi_count": len([t for t in tables if t["lite"]]),
            "regular_cfg0_step_values": base_deltas,
            "regular_cfg0_step_is_0x100": base_deltas == [0x100] * (len(base_deltas)),
            "all_tables_0x20c": all(t["size"] == 0x20C for t in tables),
            "all_named_offsets_aligned": all(
                t["derived"]["registers_4byte_aligned"] for t in tables
            ),
        },
        "smmu_handle_observations": {
            "state_stride": "0x1880",
            "state_mapping_index": "handle >> 16",
            "resource_id_field": "handle & 0xffff",
            "mapping_record_offset": "0x1c0",
            "mapping_key_offsets": ["0x1f0", "0x1f4"],
            "mapped_pointer_offset": "0x20",
            "evidence": [
                "cam_smmu_get_handle constructs the returned handle from a 16-bit context slot shifted left by 16 and a 16-bit resource id",
                "cam_smmu_map_user_iova and cam_smmu_get_iova index the per-context state with a 0x1880-byte stride",
                "the map/get routines use the mapping record at +0x1c0 and compare the resource key before returning the mapping",
            ],
            "unresolved": [
                "the relocatable object alone does not prove the final IOVA width or page-table format",
                "no physical IOVA mapping was attempted in this stage",
            ],
        },
        "functions": functions,
        "safety": {
            "mmio_access": False,
            "smmu_route": False,
            "dma": False,
            "module_load": False,
        },
    }
    text = json.dumps(report, indent=2, sort_keys=True) + "\n"
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(text)
    else:
        print(text, end="")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
