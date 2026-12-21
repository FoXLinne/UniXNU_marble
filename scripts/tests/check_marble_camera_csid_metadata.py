#!/usr/bin/env python3
"""Host assertions for the offline camera.ko CSID metadata report."""

from __future__ import annotations

import json
import sys
from pathlib import Path


def main() -> int:
    if len(sys.argv) != 2:
        raise SystemExit("usage: check_marble_camera_csid_metadata.py report.json")
    report = json.loads(Path(sys.argv[1]).read_text())
    checks = report["checks"]
    assert checks["table_count"] == 9
    assert checks["regular_rdi_count"] == 5
    assert checks["lite_rdi_count"] == 4
    assert checks["all_tables_0x20c"]
    assert checks["all_named_offsets_aligned"]
    assert checks["regular_cfg0_step_is_0x100"]
    assert checks["regular_cfg0_step_values"] == [0x100] * 4

    tables = {t["symbol"]: t for t in report["rdi_tables"]}
    rdi0 = tables["cam_ife_csid_780_rdi_0_reg_info"]
    assert rdi0["named_registers"]["irq_status"] == "0x0ec"
    assert rdi0["named_registers"]["cfg0"] == "0x500"
    assert rdi0["named_registers"]["ctrl"] == "0x504"
    assert rdi0["named_registers"]["cfg1"] == "0x510"

    smmu = report["smmu_handle_observations"]
    assert smmu["state_stride"] == "0x1880"
    assert smmu["state_mapping_index"] == "handle >> 16"
    assert smmu["resource_id_field"] == "handle & 0xffff"
    assert smmu["mapping_record_offset"] == "0x1c0"

    functions = {f["name"]: f for f in report["functions"]}
    assert functions["cam_ife_csid_ver2_start"]["offset"] == "0x72298"
    assert functions["cam_ife_csid_ver2_stop"]["offset"] == "0x7422c"
    assert functions["cam_smmu_map_user_iova"]["offset"] == "0x37388"
    assert functions["cam_smmu_get_iova"]["offset"] == "0x38510"
    assert any(
        c["symbol"] == "cam_io_w_mb"
        for c in functions["cam_ife_csid_ver2_start"]["call_sites"]
    )
    assert any(
        c["symbol"] == "iommu_cb_set.llvm.14213754361424387807"
        for c in functions["cam_smmu_map_user_iova"]["call_sites"]
    )
    assert report["safety"] == {
        "mmio_access": False,
        "smmu_route": False,
        "dma": False,
        "module_load": False,
    }
    print("PASS: CSID 780/Lite metadata and SMMU handle facts are stable")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
