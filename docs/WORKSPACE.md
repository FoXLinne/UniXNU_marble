# 日常操作

在工作区根目录或设备仓执行。工作区入口是指向 `work/UniXNU-marble/marble` 的软链接。

| 命令 | 结果 |
| --- | --- |
| `./marble` | 显示可启动版本、最近构建、最近临时启动及文件路径 |
| `./marble build` | 重编译内核、NativeMetal 与界面插件，生成临时包。可追加名称 |
| `./marble build --only metal` | 复用内核，重编译 NativeMetal 和界面插件 |
| `./marble build --only kernel` | 复用插件，重编译内核 |
| `./marble build --only pack` | 复用内核与插件，重建 EFI、HAL 与蓝牙服务 |
| `./marble boot latest` | 从 Fastboot 或 RootStage 临时启动新包。省略名称使用 `current`，指定名称可回退 |
| `./marble check` | 发送镜像后 75 秒内自动等待 RootStage 与内核就绪。运行内核 UUID 匹配且 SpringBoard 和 backboardd 运行时更新 `current` |
| `./marble log` | 用最近启动的配套内核读取末尾 128 KiB 和 panic 文本，覆盖该候选的 `kernel.log` |

每次打包均重建 EFI、音频与触觉 HAL、蓝牙用户态服务，随包携带视频固件。快速构建仅在源码版本匹配且工作区干净时复用编译结果。

接一台设备。`fastboot devices` 显示 `marble` 时，`boot` 通过 RootStage 请求重启到引导加载器。出现硬件序列号后核对机型并临时启动。一次由一个工具读取 USB。

## 文件归属

[CURRENT.json](../CURRENT.json) 固定工作区入口。进入 `outputs/UniXNU_marble/ios18-port/native-metal/` 可查看以下内容。

- `current`、`latest` 和 `last-boot` 指向 `final/<名称>/`。镜像、符号内核、运行插件包、补丁列表和机器清单在同一目录。构建成功后更新 `latest`，Fastboot 发送成功后更新 `last-boot`。
- `final/` 上限八份。打包前按镜像时间淘汰最旧的空闲候选，保护三个指针和含额外文件的目录。临时打包目录用完即删。构建日志按步骤覆盖。
- `kernel/`、`userspace/` 复用编译结果。`inputs/` 保存固定模板及共享输入。故障排查从 `./marble log` 和一条相关的进程或驱动记录开始，复现结束后清理临时转储。
- 工作区 `cache/` 存设备备份和分区资料。`outputs/UniXNU_marble/history/` 与 `records/` 是历史资料。Git 记录功能改动，[功能进度](IOS18-PORT.md) 记录验证结论和待办。
