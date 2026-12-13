# UniXNU marble

Redmi Note 12 Turbo / POCO F5，SM7475、Adreno 725，iOS 18.7.11（22H384）。

在工作区根目录或设备仓执行 `./marble`，查看可启动镜像、配套内核和最近构建。首次进入请读[功能进度](docs/IOS18-PORT.md)。常用命令见[工作区](docs/WORKSPACE.md)，依赖和主机检查见[构建说明](docs/BUILDING.md)。

| 位置 | 用途 |
| --- | --- |
| [设备仓](https://github.com/FoXLinne/UniXNU_marble/tree/port/ios18.7.11-marble) | `work/UniXNU-marble`，板级驱动、固件、HAL、XNU 补丁和打包 |
| [NativeMetal](https://github.com/FoXLinne/NativeMetal/tree/port/marble-a725-ios18) | `work/upstream/NativeMetal`，Objective-C 前端、AIR、PM4、Rust |
| [脚本](scripts/README.md) | 构建、诊断及独立工具 |
| [历史参考](records/README.md) | 早期实验和来源。板级接口见 [BRINGUP](docs/BRINGUP.md) |

本地构建复用工作区的 22H384 系统输入、工具链、固件及编译目录。Git 保存源码与维护入口。
