# 构建 iOS 18

工作区或设备仓执行 `./marble build`。启动与回退见[日常操作](WORKSPACE.md)。本机使用 Xcode、iPhoneOS SDK、Homebrew LLVM 和 LLD、Rust、mtools，以及 `tools/marble-build/venv` 中的 Python 3.12。

## 输入

- 系统与存储由 `profiles/ios-18.7.11-22H384.toml` 和 `profiles/marble-storage-22H384.json` 指定。挂载 22H384 的 N841OS，默认路径 `/Volumes/CrystalUpdate22H384.N841OS`，可用 `MARBLE_OS` 覆盖。原盘位于工作区 `outputs/UniXNU_marble/ios18_arm64e/ipsw/22H384/094-31934-044.dmg`。
- 板级代码来自本仓 `package/`、`hal/`、`ios18/source/` 和 `ios18/sources/`。固件使用 `firmware/source/` 与 `firmware/inputs/`。NativeMetal 取自 `work/upstream/NativeMetal` 的本地检出，Mesa 与 A725 固件使用 `work/UniXNU/.cache/`。
- 以 `outputs/UniXNU_marble/ios18-port/` 为基准，`power-v62-ios18/build/` 是 XNU 工作树与 SDK 缓存。日常输出在 `native-metal/`。`inputs/board.json` 固定启动参数与卷信息，同目录保存设备树、信任缓存、USB 参考内核和共享资源。保留 `video-firmware/`、Mesa 编译库及 `air-cache.nmpack`。

## 组件来源

`build_ios18_native_metal_kernel.py` 按同一张表应用和导出 XNU 补丁，从板级源码生成面板命令，构建平台、存储、显示、无线、视频和 GPU 驱动。`build_ios18_native_metal.py` 编译 NativeMetal 与手机界面插件。

每次打包都从本仓构建 UEFI 应用、音频与触觉 HAL、蓝牙服务及启动任务，加入 VPU 固件。RootStage 模式下屏幕亮度由 `package/MarblePkg/RootDisplay.c` 控制。改动此文件后请完整构建，让固件和内核面板命令一起更新。

默认 `--usb-owner firmware` 为七核与固件 USB。测试八核时用 `./marble build NAME --usb-owner kernel`，快速构建也需指定该选项。此配置启用内核 USB、面板和时钟服务，固件负责初始引导及异常返回。使用带 `pidlist` 与 `archive` 的 libimobiledevice 检查[原生调试通道](DEBUG.md)。

## 主机检查

在设备仓按改动选用。主机检查与真机结果分别记录。

```sh
P=../../tools/marble-build/venv/bin/python
"$P" scripts/test_marble.py
"$P" scripts/test_marble_debug.py
"$P" scripts/test_marble_package.py
"$P" scripts/test_apple_usb_cable.py
"$P" scripts/test_root_display_handoff.py
"$P" scripts/test_root_usb_reconnect.py
"$P" scripts/test_root_usb_reboot.py
"$P" scripts/test_root_usb_watchdog.py
for test in scripts/tests/check_*.py; do "$P" "$test" || break; done
ARM_SMMU_4K_DIR="$PWD/ios18/sources/ArmSmmu4K" sh ios18/sources/QcomIris/tools/check.sh
(cd ../upstream/NativeMetal && cargo test --workspace --locked)
```
