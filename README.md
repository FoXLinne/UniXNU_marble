# UniXNU marble

Redmi Note 12 Turbo / POCO F5，SM7475、Adreno 725，iOS 18.7.11（22H384）。

主线以 **apple-usb-v1** 为基准。八核 XNU 接管 Apple USB，显示刷新率 120 Hz，图形栈采用 NativeMetal。原包真机记录中 SpringBoard 与 backboardd 均已运行。各功能验证范围见[功能进度](docs/IOS18-PORT.md)。

## 复用修改

| 目标 | 入口 |
| --- | --- |
| 移植单个驱动 | [组件补丁和上游版本](patches/README.md)，附应用、校验与更新方法 |
| 重建 XNU | [22 个补丁的应用顺序](patches/xnu/series)，目标为 XNU 11417.140.69 |
| 查找板级改动 | [package](package)、[HAL](hal)、[驱动源码](ios18/sources) |
| 复用图形修复 | [NativeMetal 配套分支](https://github.com/FoXLinne/NativeMetal/tree/port/marble-a725-ios18)、[Mesa 编译器补丁](patches/mesa/native-metal-ios18.patch) |
| 核对原包与重建结果 | [版本与文件摘要](profiles/apple-usb-v1.json)、[构建核对记录](docs/BRINGUP.md) |

设备仓中的组件源码包含对应修改，构建脚本从这里取用。独立补丁供其他设备在指定的上游提交上应用。板级依赖、固件与启动参数请按目标设备调整。

## 工作区

在工作区根目录检出两个仓库。浅克隆可以节省下载量。

```sh
git clone --depth 1 -b port/ios18.7.11-marble https://github.com/FoXLinne/UniXNU_marble.git work/UniXNU-marble
git clone --depth 1 -b port/marble-a725-ios18 https://github.com/FoXLinne/NativeMetal.git work/upstream/NativeMetal
cd work/UniXNU-marble
python3 scripts/test_marble_sources.py
```

完整打包需要本机的系统镜像、固件、编译工具和设备输入。按[构建说明](docs/BUILDING.md)准备后执行 `./marble build NAME`，使用 `./marble verify NAME` 离线核验。[日常操作](docs/WORKSPACE.md)介绍临时启动和回退，[调试说明](docs/DEBUG.md)介绍 USB 与无线日志。

## 历史版本

[iOS 17、旧版 Metal 转译器和原始集成补丁](https://github.com/FoXLinne/UniXNU_marble/tree/1bcdfd353009e5227afec3c2296e8c4453a05784)保存在 Git 历史中。[早期实验记录](records/README.md)按问题索引。iOS 27 在[独立分支](https://github.com/FoXLinne/UniXNU_marble/tree/port/ios27.2-marble)维护。
