# 脚本入口

脚本相对设备仓执行，Python 环境为 `../../tools/marble-build/venv/bin/python`。构建输入见 [BUILDING.md](../docs/BUILDING.md)。

| 范围 | 入口 |
| --- | --- |
| 复用与核验 | [组件导出](export_component_patches.py)、[原包核对](check_apple_usb_v1.py)、[Mesa 构建](build_marble_mesa.py) |
| 上游与来源 | `update_upstream.sh`、`prepare_sources.py`、`snapshot_upstream.py` |
| 固件与内核 | `prepare_firmware.py`、`build_ios18_arm64e.py` |
| 系统与镜像 | `build_compact_system.py`、`pack_ios18_ufs.py` |
| GPU 与显示 | `build_ios18_native_metal.py`、`build_ios18_native_metal_kernel.py`、`capture_ios18_gpu_trace.py` |
| Wi-Fi | `build_marble_wifi.py`、`build_marble_wifi_userspace.py`、`capture_marble_wifi.py` |
| 音频与触觉 | `extract_marble_audio_acf.py`、`build_marble_haptics.py`、`capture_marble_haptics.py` |
| 主机检查 | `tests/marble_audio_graph.c`、`tests/marble_haptics_hal.c`、`../package/tests/` |
| 日常操作 | [marble](../docs/WORKSPACE.md)、`marble.py`、`clean_workspace.py` |
| 设备诊断工具参考 | `root_control.py`、`root_ui.py`、`observe_ios18_boot.py` |
