# UniXNU marble · iOS 18 归档

> **已归档，已弃用。** `os18` 保留 iOS 18.7.11 的源码和构建记录，维护工作已转至 [设备仓 os27](https://github.com/FoXLinne/UniXNU_marble/tree/os27) 和 [NativeMetal os27](https://github.com/FoXLinne/NativeMetal/tree/os27)。复现旧版时请配套使用两个仓库的 `os18` 分支。

Redmi Note 12 Turbo / POCO F5，SM7475、Adreno 725，iOS 18.7.11（22H384）。

本归档以 **apple-usb-v1** 为基准。八核 XNU 接管 Apple USB，显示刷新率 120 Hz，图形栈采用 NativeMetal。原包真机记录中 SpringBoard 与 backboardd 均已运行。各功能验证范围见[功能进度](docs/IOS18-PORT.md)。

## UFS 与 Data 容量

真机验证版本 `data240-usb-v1` 沿用 `apple-usb-rebuild-v1` 的八核内核和运行插件。在约 256 GiB 的 `unixnu` 分区内，APFS Data 容器从 64 GiB 扩至 **240 GiB**，原卷 UUID 保持一致。系统镜像和更新空间约占 16 GiB。启动后 iOS 报告总容量 240 GiB，当时用户可用约 218.2 GiB。

构建脚本根据本机 `inputs/board.json` 选择 [64 GiB 配置](profiles/marble-storage-22H384.json)或 [240 GiB 配置](profiles/marble-storage-22H384-240g.json)。容量决定 Data 的起始位置。**修改配置不会扩展 APFS 容器**，已有设备须按[卷迁移说明](docs/WORKSPACE.md#data-卷与临时启动包)完成迁移后再使用新配置。仓库提供打包配置和验证记录，真机迁移使用的临时维护镜像及设备数据留在仓库之外。

## 复用修改

| 目标 | 入口 |
| --- | --- |
| 移植单个驱动 | [组件补丁和上游版本](patches/README.md)，附应用、校验与更新方法 |
| 重建 XNU | [22 个补丁的应用顺序](patches/xnu/series)，目标为 XNU 11417.140.69 |
| 查找板级改动 | [package](package)、[HAL](hal)、[驱动源码](ios18/sources) |
| 复用图形修复 | [NativeMetal 配套分支](https://github.com/FoXLinne/NativeMetal/tree/os18)、[Mesa 编译器补丁](patches/mesa/native-metal-ios18.patch) |
| 核对原包与重建结果 | [版本与文件摘要](profiles/apple-usb-v1.json)、[构建核对记录](docs/BRINGUP.md) |

设备仓中的组件源码包含对应修改，构建脚本从这里取用。独立补丁供其他设备在指定的上游提交上应用。板级依赖、固件与启动参数请按目标设备调整。

## 工作区

在工作区根目录检出两个仓库。浅克隆可以节省下载量。

```sh
git clone --depth 1 -b os18 https://github.com/FoXLinne/UniXNU_marble.git work/UniXNU-marble
git clone --depth 1 -b os18 https://github.com/FoXLinne/NativeMetal.git work/upstream/NativeMetal
cd work/UniXNU-marble
python3 scripts/test_marble_sources.py
```

完整打包需要本机的系统镜像、固件、编译工具和设备输入。按[构建说明](docs/BUILDING.md)准备后执行 `./marble build NAME`，使用 `./marble verify NAME` 离线核验。[日常操作](docs/WORKSPACE.md)介绍临时启动和回退，[调试说明](docs/DEBUG.md)介绍 USB 与无线日志。

## 历史版本

[iOS 17、旧版 Metal 转译器和原始集成补丁](https://github.com/FoXLinne/UniXNU_marble/tree/1bcdfd353009e5227afec3c2296e8c4453a05784)保存在 Git 历史中。[早期实验记录](records/README.md)按问题索引。当前维护版本见 [iOS 27 移植记录](https://github.com/FoXLinne/UniXNU_marble/blob/os27/docs/IOS27-PORT.md)。
