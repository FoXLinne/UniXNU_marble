# marble 开发指南

设备为 Redmi Note 12 Turbo 或 POCO F5，平台 SM7475，GPU Adreno 725。设备仓与 [NativeMetal](https://github.com/FoXLinne/NativeMetal) 使用 `os27` 分支。开发版采用 RootStage 常驻 USB，固件占用亲和编号 `0x100` 的核心，XNU 使用七核。

设备上游为 [UniXNU-fuxi](https://github.com/UniXNU/UniXNU-fuxi)。对照 Xiaomi 13 的 iOS 驱动时使用 `upstream/main`，本地源码位于 `work/upstream/UniXNU-fuxi`。Adreno 740 的图形与显示实现可供对照，marble 使用 SM7475 的硬件配置。上游版本记录见 [upstream_revisions.json](upstream_revisions.json)。

在设备仓配置 Git 远程时执行以下命令。

```sh
git remote add upstream https://github.com/UniXNU/UniXNU-fuxi.git
git fetch --no-tags upstream
```

## 构建

在工作区根目录执行以下命令。

```sh
./marble build
./marble
```

| 路径 | 用途 |
| --- | --- |
| `work/UniXNU-marble` | 设备代码、板级配置、固件及补丁 |
| `work/upstream/NativeMetal` | Metal、AIR、IR3、PM4 与 XNU 提交代码 |
| `outputs/UniXNU_marble/inputs` | 本机内核 SDK、系统卷、固件、设备身份和运行资源 |
| `outputs/UniXNU_marble/build` | 编译中间文件、着色器缓存、打包目录 |
| `outputs/UniXNU_marble/development/marble.img` | Fastboot 启动与刷写镜像 |
| `outputs/UniXNU_marble/development/kernel.macho` | 同版内核，供符号解析与故障定位 |
| `outputs/UniXNU_marble/development/image.json` | 镜像、启动参数、系统卷和硬件信息 |

### 本机输入

构建主机使用 macOS、Xcode 与 iPhoneOS SDK、Python 3.11 或以上、Homebrew LLVM、LLD、dtc、mtools、Rust 1.98.0 和 rust-src。USB 工具使用工作区 `tools/marble-build/venv`、libusb 与 Android Platform Tools。构建依赖设备配套输入，克隆两个代码仓后需配置下列本机资源。

| inputs 下的路径 | 内容 |
| --- | --- |
| `sdk/` | XNU 源码与发布构建树、导出表、内核集合、板级编译记录、传感器注册表 |
| `kernel/` | XNU 的 `core.a` 与板级初始静态库 |
| `system/ipsw/` | 系统磁盘、设备树与系统信任缓存 |
| `system/os`、`system/cryptex` | 指向挂载卷根目录的链接 |
| `system/libraries.json`、`system/dyld-pins.json` | 系统 Metal 库索引与动态链接缓存数据 |
| `runtime/` | 配套的 `runtime.gpuaddon`、`owner.trustcache`、`report.json` |
| `mesa-source`、`mesa-build`、`nm_air_precompile` | Mesa 源码、编译库与主机着色器编译器 |
| `firmware/` | `uefi/` 内的引导程序、`adsp2.mbn` 和 `slpi2.mbn` |
| `board.json`、`identity.adt` | 安装数据与本机身份 |

蜂窝组件使用 `work/upstream/QcomBaseband-marble` 与 `work/upstream/unixnu-xigua`。语音校准来自 `cache/marble-voice-local/packs`，界面设备树来自 `cache/device-identity/d37`。设备专属输入、签名材料与调试日志存放在本机。

## 启动与刷写

`./marble bootloader` 通过 RootStage2 协议发送 `reboot-bootloader`，识别匹配的引导加载器 Fastboot 后输出序列号。设备处于引导加载器 Fastboot 时可执行 `./marble boot` 临时启动。

持久启动使用 B 槽。以下命令覆盖 `boot_b` 并激活 B 槽，要求设备已安装配套系统卷与 Data 卷。请在工作区根目录执行，使用引导加载器显示的硬件序列号。

```sh
./marble bootloader
serial=$(fastboot devices | awk '$2 == "fastboot" {print $1}')
fastboot -s "$serial" flash boot_b outputs/UniXNU_marble/development/marble.img &&
fastboot -s "$serial" set_active b &&
fastboot -s "$serial" reboot
```

## 设备配置

[board.toml](board.toml) 定义设备树、启动参数和分区容量。[系统清单](profiles/system.json) 定义运行系统版本及磁盘资源，[内核配置](profiles/os/kernel/profile.toml) 定义内核 ABI、工具链部署目标及预链接输入。[存储配置](profiles/storage.json) 记录已安装 Data 卷的身份与容量。

[构建入口](scripts/build_device.py) 编译板级驱动、音频和基带绑定、IOKit 服务、NativeMetal 及界面库，组装系统服务与壁纸。打包器写入 RootStage、内核、设备树、ADSP、SLPI、运行资源和系统卷映射。内核 SDK 与运行系统分别按各自的配置读取。

| 子系统 | 开发版配置 |
| --- | --- |
| 显示与图形 | 1080 × 2400 面板、120 Hz、DPU、BGRA、UBWC、NativeMetal、系统 AIR 预编译缓存 |
| 音频与触感 | AudioReach、AW88263 扬声器、麦克风、通话链路和触感服务 |
| 网络 | WCN6855 Wi-Fi、认证服务、基带、IPA、蜂窝数据及语音 |
| 传感器与电源 | SLPI、传感器注册表、HID、自动亮度、充电和休眠 |
| 系统界面 | 屏幕几何、灵动岛、横屏合成、壁纸扩展、动态模板与本地化资源 |
| 蓝牙 | 源码留作开发，启动参数为 `bluetooth=0`，运行包停用蓝牙服务 |

### 图形驱动

[fuxi](https://github.com/UniXNU/UniXNU-fuxi/tree/e328da9) 的设备依赖为 Adreno740 `7bc4d61`、GopFramebuffer `06b3fbf`、QcomDsiDcsDisplay `8e6c3ca` 与 NativeMetal `349bfcf`。marble 使用 SM7475 的 VIG0 至 VIG3、LM0、视频模式 VBlank 和 32 MiB 映射槽。四层合成支持 BGRA、UBWC4 BGRA、l10r 与 RGhA。视频 YUV 转换交给 Metal。

显示驱动按图层处理局部提交，使用双队列完成信号和十二个映射槽管理帧生命周期。横屏继续沿用 QuartzCore 的着色器旋转路径（`MarblePhoneUI.m`）。AIR 预编译包命中时跳过可写目录探测，运行时缓存使用 backboardd 或应用容器目录。

## 维护

系统升级时替换系统清单、对应磁盘与挂载卷、系统库索引、动态链接缓存数据和运行资源。内核 ABI 变化时同步设备 SDK、预链接符号、补丁与音频绑定。共享源码位于 `shared/source` 与 `shared/sources`。板级适配位于 `package`、`hal`、`dts` 和 `patches`。组件来源见 [source_origins.json](source_origins.json)，蜂窝代码来源见 [UPSTREAM.json](package/xigua/UPSTREAM.json)。

开发记录采用 Git 主线。本版配套 [NativeMetal c311544](https://github.com/FoXLinne/NativeMetal/commit/c311544)，镜像中的 `gpu-build.json` 记录驱动版本。

```sh
git -C work/UniXNU-marble log --first-parent --oneline
```
