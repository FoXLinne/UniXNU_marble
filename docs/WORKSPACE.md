# 日常操作

在工作区根目录或设备仓执行。工作区入口是指向 `work/UniXNU-marble/marble` 的软链接。

| 命令 | 结果 |
| --- | --- |
| `./marble` | 显示可启动版本、最近构建、最近临时启动及文件路径 |
| `./marble build` | 重编译内核、NativeMetal 与界面插件，生成临时包。可追加名称 |
| `./marble build NAME --usb-owner kernel` | 构建八核 Apple USB 候选。默认采用此配置。七核 RootStage 使用 `--usb-owner firmware` |
| `./marble build --only metal` | 复用内核，重编译 NativeMetal 和界面插件 |
| `./marble build --only kernel` | 复用插件，重编译内核 |
| `./marble build --only pack` | 复用内核与插件，重建 EFI、HAL 与蓝牙服务 |
| `./marble verify latest --against current` | 离线解包并核对候选、内核、设备树、Data 配置、插件和信任缓存。省略 `--against current` 时跳过两份运行插件的文件比较 |
| `./marble boot latest` | 从引导加载器 Fastboot 或 RootStage 临时启动新包。省略名称使用 `current`，可回退到 Data 布局匹配的候选 |
| `./marble boot NAME --wait-for SERIAL` | 被动等待指定硬件序列号进入引导加载器，最长 60 秒。核对机型和引导阶段后交付一次 |
| `./marble fastboot` | 从 RootStage 请求复位并检查引导加载器，设备已在引导加载器时核对状态 |
| `./marble check` | 发送后 75 秒内等待启动。七核经 RootStage 查看内核，八核经已配对的 Apple USB 或 Wi-Fi 核对核心数和启动会话。两者均要求内核 UUID 匹配且 SpringBoard 和 backboardd 运行，验收通过后才更新 `current` |
| `./marble debug` | 列出本机模板匹配的 Apple 连接以及 Fastboot 状态 |
| `./marble debug follow` | 连续接收实时日志，支持 USB 与 Wi-Fi 断线重连。可加 `--kernel`、`--via usb` 或 `--via wifi`、`--seconds 60` |
| `./marble debug archive --output PATH` | 按需请求手机留存的日志，默认回溯 120 秒，输出为新的 tar 文件。支持 `--via` 和 `--seconds` |
| `./marble debug probe` | 查询界面进程和 Apple USB 驱动属性，可加 `--via usb` 或 `--via wifi` |
| `./marble sleep` | 验证八核运行会话，经 Apple 诊断服务请求一次休眠。可加 `--via usb` 或 `--via wifi`，休眠可能中断连接 |
| `./marble log` | 在 RootStage 可读取保留内存时，用最近启动的配套内核读取末尾 128 KiB 和 panic 文本，覆盖该候选的 `kernel.log` |

每次打包均重建 EFI、音频与触觉 HAL、蓝牙用户态服务，随包携带视频固件。快速构建仅在源码版本匹配且工作区干净时复用编译结果。

新构建记录整包 SHA-256，临时启动命令在请求复位前检查。旧包沿用原有流程。

常规临时启动时接一台设备。`fastboot devices` 显示 `marble` 时，`boot` 和 `fastboot` 通过 RootStage 请求硬件复位，操作前结束写盘任务并取回需要的日志。`--wait-for` 仅等待指定的引导加载器。Apple USB 运行时可用实体按键回到引导加载器。硬件序列号和 Apple UDID 分别使用。

同一时间由一个工具访问 RootStage。Apple 日志订阅可在另一个终端与构建或验收同时运行。配对与留存要求、真机验收计划见[调试与恢复](DEBUG.md)。

## 文件归属

[CURRENT.json](../CURRENT.json) 固定工作区入口。进入 `outputs/UniXNU_marble/ios18-port/native-metal/` 可查看以下内容。

- `current`、`latest` 和 `last-boot` 指向 `final/<名称>/`。镜像、符号内核、运行插件包、补丁列表和机器清单在同一目录。构建成功后更新 `latest`，Fastboot 发送成功后更新 `last-boot`。
- `final/` 上限八份。打包前按镜像时间淘汰最旧的空闲候选，保护三个指针和含额外文件的目录。临时打包目录用完即删。构建日志按步骤覆盖。
- `kernel/`、`userspace/` 复用编译结果。`inputs/` 保存固定模板及共享输入。故障排查从 `./marble log` 和一条相关的进程或驱动记录开始，复现结束后清理临时转储。
- 工作区 `cache/` 存设备备份和分区资料。`outputs/UniXNU_marble/history/` 与 `records/` 是历史资料。Git 记录功能改动，[功能进度](IOS18-PORT.md) 记录验证结论和待办。


## Data 卷与临时启动包

`unixnu` 分区开头存放系统镜像，尾部预留 1 MiB。Data 起点为分区字节数减去 1 MiB 和 Data 容量。扩容时须离线备份原卷、在副本上扩展 APFS 容器、验证卷 UUID 和文件系统，将扩展后的内容迁至新起点并回读校验。系统镜像末端到新起点至少留 4 MiB。迁移完成后同步本机 `inputs/board.json` 并重新打包。

**旧包会按旧容量定位卷起点，可能在新容器内写入。** 本地有 `inputs/board.json` 时，`./marble boot` 在重启前核对候选清单中的 Data 容量和卷 UUID。配置文件摘要用于打包。手动使用 Fastboot 或缺少本机配置时，请自行核对卷布局。若需回退内核，使用迁移后的存储配置打包旧内核。原卷的离线备份用于恢复，保留在设备上的旧数据会被新容器逐步复用。
