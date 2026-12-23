# UniXNU marble

Redmi Note 12 Turbo / POCO F5 的 iOS 移植，使用高通 SM7475 和 Adreno 725。默认分支 `os27` 维护 **iOS 27.3.1（24C101）**。设备仓与 [NativeMetal](https://github.com/FoXLinne/NativeMetal/tree/os27) 使用同名分支。

| 系统 | 维护状态 | 设备仓 | NativeMetal |
| --- | --- | --- | --- |
| iOS 27.3.1 · 24C101 | 当前主线 | [os27](https://github.com/FoXLinne/UniXNU_marble/tree/os27) | [os27](https://github.com/FoXLinne/NativeMetal/tree/os27) |
| iOS 18.7.11 · 22H384 | 已归档，停止维护 | [os18](https://github.com/FoXLinne/UniXNU_marble/tree/os18) | [os18](https://github.com/FoXLinne/NativeMetal/tree/os18) |

## 当前进度

八核 XNU 接管 Apple USB，NativeMetal 负责图形渲染，DPU 将画面输出到 1080 × 2400 的 120 Hz 面板。[iOS 27 移植记录](docs/IOS27-PORT.md)按系统版本列出蜂窝数据、休眠唤醒、USB 恢复和界面适配的实机结果，另保留 iOS 27.2（24B119）的构建记录。

## 工作区

在工作区根目录执行以下命令。设备仓的构建脚本从 `work/upstream/NativeMetal` 读取驱动源码。

```sh
git clone --depth 1 --branch os27 https://github.com/FoXLinne/UniXNU_marble.git work/UniXNU-marble
git clone --depth 1 --branch os27 https://github.com/FoXLinne/NativeMetal.git work/upstream/NativeMetal
cd work/UniXNU-marble
```

构建需要本地系统镜像、固件、工具链和设备输入。已有完整工作区可用 `./marble os27` 查看当前镜像。构建与临时启动见 [iOS 27 操作说明](docs/IOS27-PORT.md)，24C101 的电源与界面版本使用 [build_ios27_power.py](scripts/build_ios27_power.py)。

当前设备使用 240 GiB APFS Data 容器。打包前请核对实际卷容量、起始位置和 UUID。存储配置决定镜像布局，扩容步骤见 [Data 卷与临时启动包](docs/WORKSPACE.md#data-卷与临时启动包)。

## 源码与资料

- [板级驱动](package)、[硬件抽象层](hal)、[共用驱动源码](ios18/sources)和[组件补丁](patches/README.md)
- [系统版本与设备配置](profiles/os)、[屏幕适配](docs/DISPLAY-ADAPTATION.md)和 [USB 调试](docs/DEBUG.md)
- [24B119 蜂窝网络与通话](docs/CELLULAR.md)、[m16t Wi-Fi 固件](docs/MARBLE-WIFI-M16T-FIRMWARE.md)和[本机 IPA 安装器](apps/Installer/README.md)
- [iOS 18 归档说明](https://github.com/FoXLinne/UniXNU_marble/tree/os18)、[iOS 17 源码快照](https://github.com/FoXLinne/UniXNU_marble/tree/1bcdfd353009e5227afec3c2296e8c4453a05784)和[早期实验记录](records/README.md)
