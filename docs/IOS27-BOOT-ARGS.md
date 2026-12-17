# marble 启动参数对照

2026-12-17 核对六份临时镜像的内核参数。iOS 18 为 `metal74-v5`，27.2 原版为移植 NativeMetal 后的 `native-metal`，面板优化版为 `daily-metal`，共用 GPU 版为 `aligned-metal`，整板调试版为 `board-metal`，八核版为 `apple-usb`。表中空白表示镜像省略该参数，默认值取决于对应驱动。

| 参数 | iOS 18 | 27.2 原版 | 27.2 优化版 | 27.2 共用驱动版 | 27.2 整板调试 | 27.2 八核 |
| --- | --- | --- | --- | --- | --- | --- |
| `-no_slto_panic` |  | 启用 |  |  |  |  |
| `-v` |  | 启用 |  |  |  |  |
| `aks` |  | 1 | 1 | 1 | 1 | 1 |
| `appsync` | 1 | 1 | 1 | 1 | 1 | 1 |
| `armcpu-edge` | 1 |  | 1 | 1 | 1 | 1 |
| `armcpu-ipi-intid` |  | 1 | 1 | 1 |  |  |
| `armcpu-redist-ipi` |  | 1 | 1 | 1 |  |  |
| `armcpu-self-ipi` | 1 | 1 | 1 | 1 | 1 | 1 |
| `bluetooth` |  | 0 | 0 | 0 | 0 | 0 |
| `cpus` | 8 | 8 | 8 | 8 | 7 | 8 |
| `darkwake` | 0 |  | 0 | 0 | 0 | 0 |
| `debug` |  | 0x14e |  |  |  |  |
| `diag` |  | 1 |  |  |  |  |
| `dpu-scanout` |  | 1 | 3 |  |  |  |
| `early-retire` |  | 0 | 0 |  |  |  |
| `early_console` |  | 1 |  |  |  |  |
| `enable-acsleep` |  |  | 1 | 1 | 1 |  |
| `fb-bgra` |  | 1 | 1 |  |  |  |
| `fb-gpu` |  | 1 | 1 |  |  |  |
| `gpu-addon` | 1 | 1 | 1 |  |  |  |
| `gpu-preempt` |  | 2 |  |  |  |  |
| `gpu-trace` |  |  | 0 | 0 | 0 | 0 |
| `gpu-ttbr` |  | 2 | 2 | 2 | 2 | 2 |
| `keepsyms` |  | 1 |  |  |  |  |
| `log-gpu` | 0 |  | 0 | 0 | 0 | 0 |
| `marble-adreno` | 1 | 1 | 1 | 1 | 1 | 1 |
| `marble-audio` | 2 | 2 | 2 | 2 | 2 | 2 |
| `marble-display-flip` | 1 | 1 | 1 | 1 | 1 | 1 |
| `marble-display-mmio` | 1 | 1 | 1 | 1 | 1 | 1 |
| `marble-display-scale` | 3 | 3 | 3 | 3 | 3 | 3 |
| `marble-haptics` | 2 | 2 | 2 | 2 | 2 | 2 |
| `marble-native-services` | 1 | 1 | 1 | 1 | 0 | 1 |
| `marble-skip-setup` | 1 | 1 | 1 | 1 | 1 | 1 |
| `marble-sleep` | 1 | 1 | 1 | 1 | 1 | 1 |
| `marble-ufs` | 1 | 1 | 1 | 1 | 1 | 1 |
| `marble-ui-identity` | 1602 | 1602 | 1602 | 1602 | 1602 | 1602 |
| `marble-wifi` | 4 | 4 | 4 | 4 | 4 | 4 |
| `marble-wifi-service` | 1 | 1 | 1 | 1 | 1 | 1 |
| `memory-outside` |  | 1 | 1 | 1 | 1 | 1 |
| `msgbuf` | 1048576 | 4194304 | 1048576 | 1048576 | 1048576 | 1048576 |
| `no-lc` | 1 | 1 | 1 | 1 | 1 | 1 |
| `offline-key-events` | 1 | 1 | 1 | 1 | 1 | 1 |
| `offline-legacy-cpu-present` | 1 | 1 | 1 | 1 | 1 | 1 |
| `offline-legacy-gop` | 1 | 1 | 1 | 1 | 1 | 1 |
| `offline-legacy-phase` | 4 | 4 | 4 | 4 | 4 | 4 |
| `offline-legacy-pm` | 1 | 1 | 1 | 1 | 1 | 1 |
| `offline-legacy-register` | 1 | 1 | 1 | 1 | 1 | 1 |
| `offline-legacy-retire` | 1 | 1 | 1 | 1 | 1 | 1 |
| `offline-legacy-transfer` | 1 | 1 | 1 | 1 | 1 | 1 |
| `offline-legacy-validate` | 1 | 1 | 1 | 1 | 1 | 1 |
| `owner-dataprotect` | 1 | 1 | 1 | 1 | 1 | 1 |
| `owner-staged-apps` | 1 | 1 | 1 | 1 | 1 | 1 |
| `qbt` | 1 |  |  |  |  |  |
| `rootstage-runtime-usb` | 1 | 3 | 3 | 3 | 3 | 1 |
| `serial` |  | 3 |  |  |  |  |
| `sheng-aks` | 1 | 1 | 1 | 1 | 1 | 1 |
| `sheng-aks-sls` | 3 | 3 | 3 | 3 | 3 | 3 |
| `sheng-disable-jobs` | com.apple.CommCenter,com.apple.fairplayd.H2,com.apple.lskdd | com.apple.CommCenter,com.apple.locationd,com.apple.fairplayd.H2 | com.apple.CommCenter,com.apple.fairplayd.H2,com.apple.lskdd | com.apple.CommCenter,com.apple.fairplayd.H2,com.apple.lskdd | com.apple.CommCenter,com.apple.fairplayd.H2,com.apple.lskdd | com.apple.CommCenter,com.apple.fairplayd.H2,com.apple.lskdd |
| `sheng-dpu-scanout` | 3 |  |  | 3 | 3 | 3 |
| `sheng-early-retire` | 0 |  |  | 0 | 0 | 0 |
| `sheng-fb-bgra` | 1 |  |  | 1 | 1 | 1 |
| `sheng-fb-gpu` | 1 |  |  | 1 | 1 | 1 |
| `sheng-gpu-addon` | 1 | 1 | 1 | 1 | 1 | 1 |
| `sheng-gpu-preempt` | 2 |  | 2 | 2 | 2 | 2 |
| `sheng-gpu-trace` | 0 |  |  |  |  |  |
| `sheng-gpu-ttbr` | 2 |  |  |  |  |  |
| `sheng-metal-flow` | 1 |  |  |  |  |  |
| `sheng-no-lc` | 1 |  |  |  |  |  |
| `sheng-vsync` | 120 |  |  | 120 | 120 | 120 |
| `sheng-vsync-fixed` | 1 |  |  | 1 | 1 | 1 |
| `smp` | 1 | 1 | 1 | 1 | 1 | 1 |
| `vsync` |  | 120 | 120 |  |  |  |
| `vsync-fixed` |  | 1 | 1 |  |  |  |

## 整板配置

`board-metal` 为固件 USB 保留 CPU 0x100，XNU 使用七核。`apple-usb` 将 DWC3 和八核交给 XNU。两者共用 UFS、Adreno、面板、音频、视频、触觉、按键、Wi-Fi、处理器与休眠驱动。蓝牙关闭。CPU 中断使用共用 ArmCpu 实现，27.2 另提供物理 MPIDR 接口。

## 共用驱动版

`aligned-metal` 使用和 iOS 18 相同的 Adreno、GOP 和 DPU 源文件。显示驱动读取 `sheng-vsync=120`、`sheng-vsync-fixed=1`、`sheng-dpu-scanout=3`、`sheng-fb-gpu=1` 和 `sheng-early-retire=0`。Adreno 源码读取 `gpu-ttbr=2` 与 `gpu-trace=0`，板级双环抢占读取 `sheng-gpu-preempt=2`。运行包由 `sheng-gpu-addon=1` 加载。GPU 自有缓冲区与设备端的一致性由 MarbleAdreno 默认开启。

验收通过内核计数器核对提交清单、DPU 缩放锁存、直出、回收、错误及面板时钟。启动参数由 `scripts/pack_ios27.py` 按运行包 ABI 生成，打包时核对内核提交方法及缩放符号。

## 历史发布内核的生效条件

- 24B119 发布对象的显示驱动读取 `vsync`、`vsync-fixed`、`fb-gpu`、`dpu-scanout`。iOS 18 同类参数带 `sheng-` 前缀。两版板级 GPU 抢占均读取 `sheng-gpu-preempt`，27.2 默认值也是 2。GPU 地址空间、提前回收和调试参数按对应版本命名。27.2 使用 `no-lc`。旧桥接插件的 `sheng-metal-flow` 仅用于旧版路径。
- 27.2 的 `vsync=120` 负责合成器时序。固件通过 `root.panelhz` 请求面板切换，保留原有的时序检测和失败回滚。验收读取 DPU 帧计数器和硬件时钟。应用实际呈现间隔还取决于合成、缩放和 GPU 负载。
- 27.2 的 `dpu-scanout=3` 允许尺寸匹配的 BGRA 画面直出。当前发布内核对缩放帧使用 GOP，iOS 18 的硬件缩放逻辑属于新版内核驱动。
- 27.2 保留中断配置和额外内存窗口，CPU 0x100 运行 RootStage，其余七核交给 XNU。iOS 18 的 Apple USB 与蓝牙运行组件有独立依赖。日常启动包省去 `root.stage`，无需主机发出继续指令。保留 `root.gicawake` 和 `root.trace` 用于中断状态与启动事件检查。
