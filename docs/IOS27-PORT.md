# marble iOS 27.2 24B119

工作分支为 `os27`。设备仓基线为 `90232fb1`。工作区命令使用 `./marble os27`，本机安装记录位于 `outputs/UniXNU_marble/ios27_24B119/os27/boot/installation.json`。系统卷切换后，默认状态、启动和验收入口也读取该记录。

| 命令 | 用途 |
| --- | --- |
| `./marble os27 build` | 从本地 XNU 发布对象重新生成预链接内核、诊断内核、固件和运行包 |
| `./marble os27 verify` | 离线核对启动包、CPU 分配、Data 布局、运行包与信任缓存 |
| `./marble os27 boot` | 从引导加载器 Fastboot 临时启动，放行 RootStage，检查界面进程 |
| `./marble os27 check` | 读取本次启动的内核 UUID、核心数、Data 容量和界面进程 |

## 构建材料

本机输入目录为 `outputs/UniXNU_marble/ios27_24B119`。保留 `ipsw/24B119`、`tree/build/xnu`、`kernel.layout.json`、v49 各组件及 `os27/runtime`。重组运行包时以只读方式挂载 `141-08279-215.dmg` 到 `/Volumes/RaveB24B119.N104OS`。构建脚本逐个检查 v49 的 720 个文件。

公用固件、面板、设备树、资源打包和 USB 工具来自设备仓。系统差异位于 `profiles/os/ios-27.2-24B119`、`patches/DarwinBoot`、`patches/XnuPrelink/ios27-24B119` 及 27 专用脚本。XNU 12377.121.6 使用 11 月 17 日的编译产物，内核驱动随该对象提供。运行包使用 v49 的 AdrenoMetal 与 Turnip。新版 NativeMetal 和当前分支的内核显示驱动另行移植。

## 存储与启动

OrangeFox 下运行 `scripts/install_ios27.py --serial SERIAL` 检查布局，明确传入 `--write` 才会安装 OS、SystemOS 和 KernelSeed。安装过程保留 RTC 校准，按 240 GiB APFS 容器起点限制写入范围。系统清单在各段写完后更新。Data 由系统在首次启动时迁移。临时启动包使用内嵌 KernelSeed，CPU 0x100 用于 RootStage USB，其余七核交给 XNU。

## 2026-12-17 真机验收

OrangeFox 写入 24B119，Data 起点为 17180897280 字节，系统末端距 Data 1651793920 字节。原有卷 UUID 保持一致，APFS 挂载完成，容量 257698037760 字节。首轮内核检查 360w-800h 墙纸目录时报错 2，兼容包在 375w-812h 资源外补充相同的 Wallpaper.plist。v49 缺少新版蓝牙运行文件，本次启动参数使用 `bluetooth=0`。

临时镜像 `68edd4d0` 真机启动通过。内核 UUID 为 `e9f023cb-ebdb-3abf-be6b-52bfc21a86b6`，七核，launchd PID 1、SpringBoard PID 30、backboardd PID 68。观察到 993 次 GPU 呈现完成，失败计数为零，界面进程退出计数为零。Wi-Fi 已有网络流量。单个应用的数据完整性和后续版本驱动适配另行验证。
