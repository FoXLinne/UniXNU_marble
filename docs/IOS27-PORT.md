# marble iOS 27.2 24B119

工作分支为 `os27`。27.2 启动基线为 `2ec5e50e`。工作区命令使用 `./marble os27`，本机安装记录位于 `outputs/UniXNU_marble/ios27_24B119/os27/boot/installation.json`。系统卷切换后，默认状态、启动和验收入口也读取该记录。

| 命令 | 用途 |
| --- | --- |
| `./marble os27 build` | 构建 NativeMetal、预链接内核、固件和运行包 |
| `./marble os27 verify` | 离线核对启动包、CPU 分配、Data 布局、运行包与信任缓存 |
| `./marble os27 boot` | 从引导加载器 Fastboot 临时启动，自动进入 XNU，检查界面与面板频率 |
| `./marble os27 check` | 核对内核、Data、运行组件、界面进程、GPU 提交和面板送帧 |

## 构建材料

本机输入目录为 `outputs/UniXNU_marble/ios27_24B119`。保留 `ipsw/24B119`、`tree/build/xnu`、`kernel.layout.json`、v49 各组件及 `os27/runtime`。重组运行包时以只读方式挂载 `141-08279-215.dmg` 到 `/Volumes/RaveB24B119.N104OS`。构建脚本逐个检查 v49 的 720 个文件。

公用固件、面板、设备树、资源打包和 USB 工具来自设备仓。系统差异位于 `profiles/os/ios-27.2-24B119`、`patches/DarwinBoot`、`patches/XnuPrelink/ios27-24B119` 及 27 专用脚本。XNU 12377.121.6 复用 24B119 的 RELEASE 核心归档。构建时保留 `marble-boot`、`marble-gpu` 的编译记录和生成头、`board-release.exports`、`xnu-work` 及 `tree/build` 下的链接输入。默认候选为 `aligned-metal`。旧版 GPU 缩放包可用 `./marble os27 boot --slot daily-metal` 启动。移植初版可用 `./marble os27 boot --slot native-metal` 临时启动。原版 v49 AdrenoMetal 与 Turnip 保存在 `resident`，可用 `./marble os27 boot --slot resident` 临时启动。

## 共用 GPU 驱动

`scripts/marble_gpu_sources.py` 为两个系统选择同一组板级、Adreno、SMMU 和 GOP 文件。`scripts/build_ios27_gpu_kernel.py` 使用 24B119 的头文件与编译记录重建驱动，保留该版本的原始类绑定、IOSurface 和 IOAV 适配。显示设备的第二段内存用于 PurpleGfxMem。面板命令由 `scripts/marble_panel_commands.py` 从共用固件生成。

NativeMetal 使用默认提交接口。方法 19 和 21 提交固定长度与可变长度清单，方法 20 查询缓冲区代次。DPU 从合成缓冲区读取画面，QSEED 负责缩放。验收检查实际锁存、缩放尺寸、提交清单、内存一致性、画面回收和面板时钟，GOP 拷贝数独立记录。

`os27/air-cache-system.nmpack` 收录 24B119 系统卷 300 个 Metal 库中生成的 9,017 条 A725 缓存，共 35.06 MiB。5 个库触及编译时限，已返回统计的库共报告 2,551 项预编译失败。明细见 `os27/air-cache-system.json`。共用安装程序核对运行包摘要和插件路径，匹配时跳过逐文件解压。可通过 `marble-addon-sync=1` 强制同步。

## 24B119 共用驱动验收

临时镜像 `d328ee17` 在七核、240 GiB Data 上启动，内核 UUID 为 `b946310d-d695-3068-9ef3-f7b04f347a0e`。SpringBoard 与 backboardd 运行，搜索页和键盘可见。验收记录 1,119 次清单提交，691 次缩放锁存，GPU 错误、清单错误、GOP 拷贝和界面进程退出均为零。双环发生切换，设备与自有缓冲区一致性均启用。

DPU 从 1125×2436 缩放到 1080×2400。面板实测 119.91 Hz，另一次 6.88 秒采样记录 571 次缩放锁存，平均每秒 82.98 次。分项计数依次采集，读取期间画面持续更新。

首次安装系统缓存时更新 4 个文件，随后因旧 HAL 目录名在挂载阶段中止。修正到 `haptics-hal` 后，721 个文件全部复用，写入数为零。Fastboot 返回成功至检测到首帧为 121.91 秒。小缓存直出版为 119.73 秒，采样周期约三秒。启动耗时仍需按阶段分析。

## 历史 NativeMetal 兼容包

设备仓和相邻 NativeMetal 仓都使用 `os27`。Mesa、Rust 工具链与 iOS 18 共用，见[构建说明](BUILDING.md)。`scripts/marble_native_metal.py` 负责 arm64e 编译、链接、签名与打包。27.2 专用脚本 `scripts/build_ios27_native_metal.py` 编译显示着色器，保留 v49 手机组件与兼容墙纸，替换插件及其签名记录，移除 Turnip。

11 月 17 日内核使用 Adreno ABI v2 的任务映射版本。位掩码 8 对应任务映射，方法 19 至 21 分别用于映射、解除映射和同步。NativeMetal 通过 `task-map-abi` 使用方法 5 的 128 缓冲区提交格式。此选项随内核接口选择。此模式用于 `native-metal` 和 `daily-metal`。

`package/ios27-display` 在 backboardd 创建设备后接入 GOP 三缓冲接口。显示客户端复用仓库内的 GpuScanoutClient 和 GpuScanoutPresenter。显示着色器处理 BGRA、线性与编码半浮点画面，按面板尺寸缩放。真机验收要求 GPU 提交、呈现和显示回收计数均大于零，GPU 失败与界面进程退出计数均为零。

## 存储与启动

OrangeFox 下运行 `scripts/install_ios27.py --serial SERIAL` 检查布局，明确传入 `--write` 才会安装 OS、SystemOS 和 KernelSeed。安装过程保留 RTC 校准，按 240 GiB APFS 容器起点限制写入范围。系统清单在各段写完后更新。Data 由系统在首次启动时迁移。临时启动包使用内嵌 KernelSeed，CPU 0x100 用于 RootStage USB，其余七核交给 XNU。

## 2026-12-17 真机验收

OrangeFox 写入 24B119，Data 起点为 17180897280 字节，系统末端距 Data 1651793920 字节。原有卷 UUID 保持一致，APFS 挂载完成，容量 257698037760 字节。首轮内核检查 360w-800h 墙纸目录时报错 2，兼容包在 375w-812h 资源外补充相同的 Wallpaper.plist。v49 缺少新版蓝牙运行文件，本次启动参数使用 `bluetooth=0`。

临时镜像 `68edd4d0` 真机启动通过。内核 UUID 为 `e9f023cb-ebdb-3abf-be6b-52bfc21a86b6`，七核，launchd PID 1、SpringBoard PID 30、backboardd PID 68。观察到 993 次 GPU 呈现完成，失败计数为零，界面进程退出计数为零。Wi-Fi 已有网络流量。单个应用的数据完整性和后续版本驱动适配另行验证。

## NativeMetal 真机验收

NativeMetal 分支 `os27` 使用 `0ba1335`。首版能够提交 GPU 工作，但显示客户端缺失，面板停在黑画面。接入 GPU 显示客户端后，临时启动镜像 `547580f0` 在七核、240 GiB Data 上显示主屏、搜索界面与键盘。观察到 7,873 次 GPU 提交、3,721 次呈现，GPU 失败与界面进程退出均为零。主屏背景呈黑色，运行包的 104 个墙纸文件与基线逐一相同，壁纸显示待核对。该版本沿用发布内核的显示接口，蓝牙沿用基线配置。


## 历史面板优化包

[四份镜像的完整启动参数对照](IOS27-BOOT-ARGS.md)列出 KernelSeed 中的所有参数。日常包使用 `profiles/os/ios-27.2-24B119/board.toml`，按 24B119 驱动的参数名配置固定刷新率、抢占、调度和诊断。固件在启动 XNU 前完成面板时序切换。七核 RootStage 继续提供 USB，保留 240 GiB Data。

`scripts/prepare_ios27_shaders.py` 使用共用构建目录的 `nm_air_precompile_pr74` 和挂载的 24B119 系统卷，生成 A725 专用 `os27/air-cache.nmpack`。该轮从 33 个界面库生成 388 条缓存，121 项预编译失败，由运行时按需处理。报告见 `os27/air-cache.json`。

临时包 `75e04ee0` 的固件将每帧总行数从 4832 切换到 2432。验收时 DPU 计数器实测 119.46 Hz。一次 2046 个有效帧间隔的采样中，中位数 8.35 毫秒，九十分位 11.4 毫秒。原版中位数 16.64 毫秒。界面走 GPU 缩放，DPU 直出计数为零。GPU 呈现失败和界面进程退出均为零。

从 Fastboot 返回成功计时，约 29 秒进入内核检查，124 秒内检测到呈现，134 秒通过进程和硬件时钟验收。对照包约 125 秒通过验收。启动仍需排查界面进程创建到首批 GPU 提交之间的等待。后续 `./marble os27 boot` 将首帧检测耗时记录在候选目录的 `boot-time.json`，采样周期约三秒。
