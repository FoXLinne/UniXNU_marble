# 构建 iOS 18

工作区或设备仓执行 `./marble build`。启动与回退见[日常操作](WORKSPACE.md)。本机使用 Xcode、iPhoneOS SDK、Homebrew LLVM 和 LLD、Rust、mtools，以及 `tools/marble-build/venv` 中的 Python 3.12。

## 输入

- 系统与存储由 `profiles/ios-18.7.11-22H384.toml` 和 `profiles/marble-storage-22H384*.json` 指定。挂载 22H384 的 N841OS，默认路径 `/Volumes/CrystalUpdate22H384.N841OS`，可用 `MARBLE_OS` 覆盖。原盘位于工作区 `outputs/UniXNU_marble/ios18_arm64e/ipsw/22H384/094-31934-044.dmg`。
- 板级代码来自本仓 `package/`、`hal/`、`ios18/source/` 和 `ios18/sources/`。固件使用 `firmware/source/` 与 `firmware/inputs/`。NativeMetal 取自 `work/upstream/NativeMetal` 的本地检出，A725 固件及 ADSP 输入位于 `work/UniXNU/.cache/firmware/marble/`。Mesa 独立构建，见下文。
- `./marble build` 按本地 `inputs/board.json` 的 `storage_profile_sha256` 选择存储配置，核对 `data_logical_bytes` 与 `data_uuid`。64 GiB 配置为 `marble-storage-22H384.json`，240 GiB 配置为 `marble-storage-22H384-240g.json`。这两份配置对应同一台机器在迁移前后的布局。其他设备请按实际卷 UUID、容量及配置文件摘要填写。
- 以 `outputs/UniXNU_marble/ios18-port/` 为基准，`power-v62-ios18/build/` 是 XNU 工作树与 SDK 缓存。日常输出在 `native-metal/`。`inputs/board.json` 固定启动参数与卷信息，同目录保存设备树、信任缓存、USB 参考内核和共享资源。保留 `video-firmware/`、Mesa 编译库及 `air-cache.nmpack`。

## Mesa 与参考源码

在设备仓执行。主机需要 Xcode、iPhoneOS SDK、Homebrew 的 Bison 3、Ninja、LLVM 和 LLD。Rust 使用 1.98.0 的 rust-src 和离线依赖。以下命令为 Mesa 创建独立环境。

```sh
python3.12 -m venv ../../tools/marble-build/mesa-venv
M=../../tools/marble-build/mesa-venv/bin/python
"$M" -m pip install meson==1.12.1 Mako==1.4.3 MarkupSafe==3.0.4 packaging==26.3 PyYAML==6.0.3
"$M" scripts/build_marble_mesa.py
../../tools/marble-build/venv/bin/python scripts/prepare_sources.py
```

Mesa 固定到 `85fda3b36405bcaea8bffc64aa4f2651dc90770d`，可用 `--mirror PATH` 指向包含该提交的本地 Git 仓库。构建脚本应用 [IR3 与缓存补丁](../patches/mesa/native-metal-ios18.patch)，从 Mesa 编译 11 个静态库。生成目录为 `native-metal/mesa-85fda3b3` 和 `native-metal/mesa-native-ios18`。NativeMetal 链接后检查动态依赖。

平台参考源码按 [references-22H384.json](../profiles/references-22H384.json) 核对 `work/UniXNU/refer` 下的已有检出，缺少的组件下载至 `outputs/UniXNU_marble/references`。XNU 使用系统配置中的 11417.140.69。驱动补丁的导出步骤见[复用说明](../patches/README.md)。

首次搭建还需自行准备上文的本机输入、固件工具目录、签名所需资源、22G100 USB 参考内核及 22H384 系统文件。已有工作区可以用 [基准检查](BRINGUP.md)核对输入。本轮完整打包复用了本机系统与编译缓存。

## 组件来源

`build_ios18_native_metal_kernel.py` 按同一张表应用和导出 XNU 补丁，从板级源码生成面板命令，构建平台、存储、显示、无线、视频和 GPU 驱动。`build_ios18_native_metal.py` 编译 NativeMetal 与手机界面插件。

每次打包都从本仓构建 UEFI 应用、音频与触觉 HAL、蓝牙服务及启动任务，加入 VPU 固件。RootStage 模式下屏幕亮度由 `package/MarblePkg/RootDisplay.c` 控制。改动此文件后请完整构建，让固件和内核面板命令一起更新。

默认构建八核 Apple USB。七核调试包使用 `./marble build NAME --usb-owner firmware`。八核配置启用内核 USB、面板和时钟服务，固件负责初始引导及异常返回。使用带 `pidlist` 与 `archive` 的 libimobiledevice 检查[原生调试通道](DEBUG.md)。

## 主机检查

在设备仓按改动选用。主机检查与真机结果分别记录。

```sh
P=../../tools/marble-build/venv/bin/python
"$P" scripts/test_marble_sources.py
"$P" scripts/check_marble_gpu_scanout.py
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
