# marble 八核调试与启动恢复

2026 年 12 月 14 日，适用 SM7475、iOS 18.7.11 22H384。

**建议日常开发采用八核 XNU、Apple USB 和已配对的 Wi-Fi。** 运行时由 AppleUSBXDCI 独占 DWC3。冷启动和故障返回时由固件接手。主机沿用 `./marble`、libimobiledevice 和原厂引导加载器 Fastboot。早期启动、跨重启日志、失去调度后的复位分别处理。

| 使用场景 | 可立即试用 | 待实现或验证 |
| --- | --- | --- |
| 正常运行 | Apple USB 与 Wi-Fi 接收日志、读取进程、查询板级属性、请求休眠 | 受限的按键、触控、截屏助手 |
| 拔线与重连 | 自动重订阅，按需请求手机留存的日志归档 | 锁屏反复拔插、按序号补取内核记录、待机功耗 |
| 内核异常 | 保留主机日志。若故障返回固件成功，用配套内核取回日志 | 独立内存记录、跨复位读回、八核看门狗 |
| 交付内核 | 本地核验、按硬件序列号等待引导加载器、临时启动整包 | 从 Apple 通道正常关机到 Fastboot、离线系统选择、按差异交付文件 |

## 本轮可以试用的部分

`apple-usb-v1` 是本机临时启动候选。解包检查覆盖 Android v4 头、固件标记、内核和插件摘要、两处启动参数、设备树八个 CPU 节点。XNU 预链接报告为零未解析引用、零占位函数。真机开机、拔插和待机验收待做。已验证的七核版本保留为 `photos-v1`。

| 阶段 | 命令 | 验证范围 |
| --- | --- | --- |
| 查看当前通道 | `./marble debug` | Apple USB 和 Wi-Fi 按启动模板的设备标识筛选。Fastboot 查询机型、引导阶段和活动槽位 |
| 开始接收 | `./marble debug follow` | 每次建连优先 USB，断开后尝试 Wi-Fi。已连通的 Wi-Fi 保持到会话结束。Ctrl+C 退出 |
| 定向采集 | `./marble debug follow --via wifi --kernel --seconds 60` | 指定无线连接并筛选 Apple 日志中的内核消息。日志写到标准输出，连接和中断时间写到标准错误 |
| 断线后取回近期日志 | `./marble debug archive --output PATH` | 请求手机留存的完整系统日志归档，默认回溯 120 秒。支持指定 `--seconds` 和 `--via`。目标为新的 tar 文件 |
| 查询运行状态 | `./marble debug probe` | 通过 os_trace_relay 查询两个界面进程，通过 diagnostics relay 查询 usb-drd0 的内核与启动 UUID、CPU 数、USB 中断、电源和插拔结果 |
| 请求休眠 | `./marble sleep --via usb` | 在所选通道核对八核候选、启动会话与界面进程，请求一次休眠。也可选 Wi-Fi。应答表示诊断服务已受理，深睡状态以设备记录为准 |
| 构建原生 USB 候选 | `./marble build NAME --usb-owner kernel` | 运行时八核。七核固件调试包使用 `--usb-owner firmware` |
| 离线核对 | `./marble verify latest --against current` | 核对两份临时镜像、固件 USB 标记、启动参数、设备树、内核和插件摘要及插件信任缓存模块，列出可复用文件数与变动项 |
| 临时启动 | `./marble boot apple-usb-v1` | 在引导加载器发送临时镜像。从运行中的 RootStage 发起时会触发固件复位 |
| 等待指定设备 | `./marble boot apple-usb-v1 --wait-for SERIAL` | 等待硬件序列号，最长 60 秒。忽略过渡期的 RootStage。核对机型及 `is-userspace=no` 后发送一次 |
| 验收 | `./marble check` | 配套内核的 LC_UUID、预期核心数、SpringBoard 和 backboardd 均通过，且两次属性读取处于同一启动会话，才更新八核候选的 `current` |
| 固件取证与返回 | `./marble log`、`./marble fastboot` | 前者在可读取保留内存时按 UUID 取内核日志，后者从响应中的 RootStage 请求复位或核验已在线的引导加载器。取证放在复位前 |

Mac 需安装带 `pidlist` 的 libimobiledevice，本机版本为 1.4.0。第一次使用 Apple 通道需完成解锁与配对，无线通道需在 Mac 上启用该设备的网络连接。两台设备同时可见时，工具按模板中的 `chip-id` 和 `unique-chip-id` 组合匹配完整 UDID。本机历史配对记录与此值一致。硬件 Fastboot 序列号和 Apple UDID 分别使用。

`follow` 适合在另一个终端启动，运行期间可同时构建和验收。每次创建一个订阅，握手期限 7 秒，失败后尝试另一条通道，重试间隔逐步增至 5 秒。日志静默 15 秒时查询 Mac 的设备列表。断线期间会有消息缺口。Apple 实时日志、XNU 消息缓冲区和崩溃记录各有用途。需要保留现场时，在工作区根目录执行以下命令。

```sh
umask 077
session=$(mktemp -d outputs/UniXNU_marble/debug.XXXXXXXX)
./marble debug follow >"$session/system.log" 2>"$session/connections.log"
# 断开后重新连接时，按需请求近期归档
./marble debug archive --seconds 120 --output "$session/retained.tar"
```

[libimobiledevice 1.4.0 的日志工具](https://github.com/libimobiledevice/libimobiledevice/blob/1.4.0/tools/idevicesyslog.c)忽略了 `ostrace_create_archive` 的返回值。主机向设备请求上限为 32 MiB 的归档，接收上限 64 MiB，每条通道限时 60 秒。通过 tar 文件头、有效内容及结束标记检查后，在指定目录发布私有文件。日志可能含个人信息，请放在本地输出目录。回溯范围取决于手机留存。实时消息断流或整机失去调度时，仍有丢失记录的风险。

[诊断服务的休眠请求](https://github.com/libimobiledevice/libimobiledevice/blob/1.4.0/tools/idevicediagnostics.c)可能使主机连接中断。命令按最近发送的候选核对运行状态，缺少应答时结束。恢复连接后用 `debug probe` 检查会话。这些主机流程已用模拟设备和实际子进程管道测试，待真机验证。

## 代码和设备证据

| 来源 | 值得复用的部分 | 在 marble 上的取舍 |
| --- | --- | --- |
| [UniXNU 组件表](https://github.com/UniXNU/UniXNU/blob/main/components.toml)、[USB 适配](https://unixnu.com/porting/usb)、[QcomDwc3](https://github.com/UniXNU/QcomDwc3) | 将中断、DMA、PHY、线缆状态交给板级驱动，复用系统 USB、设备复用和配对服务 | 上游验证对象为 sheng、SM8550、iPadOS 27。沿用本仓 iOS 18 ABI、SM7475 的 IRQ 165、SID 0、High Speed 配置和 PHY 校准。保留 Apple 配置 standardMuxOnly |
| [一加平板 USB 修复](https://github.com/yzddmr6/onepluspad-2pro-macos/pull/180/files) | UCSI 重新上报连接之前，保留期间的断开事件 | 本轮在 [MarbleUsb.cpp](../package/MarbleUsb.cpp) 保存待处理断开，控制器确认成功才推进状态。失败后分别等待 50、100、200 毫秒，四次失败后等新的状态变化 |
| [UniXNU 调试终端](https://unixnu.com/guide/debugging)、[giulia 协议](https://github.com/tycykp/UniXNU-OnePlus-Ace5/blob/main/docs/USB_TERMINAL.md) | 受限命令、输入到期释放、关机同步、准确匹配 Fastboot 序列号 | giulia 文档记录配置后断线或总线复位可导致驱动停机。CDC 可作独立救援镜像的传输方式。运行期保持 DWC3 单一所有者 |
| [ios-flame](https://github.com/NWylynko/ios-flame/blob/main/tools/flame-run.sh) | USB 以太网、预设返回目标、复位后用另一份镜像取证 | 借用独立读取器和有期限的测试流程。USB 以太网仍依赖控制器、调度和网络栈，适合作为备选开发通道 |
| [Apple XNU 的 KDP 实现](https://github.com/apple-oss-distributions/xnu/blob/main/osfmk/kdp/kdp_udp.c) | 交互调试需要 `MACH_KDP`、`CONFIG_KDP_INTERACTIVE_DEBUGGING` 和停机期间可用的收发回调 | 在本轮临时包的 `com.apple.kernel` 中，`_kdp_register_send_receive` 和 `_kdp_register_link` 均为 `bti c`、`ret`。若以后需要单步调试，应另建开发内核和独立传输驱动 |
| [sheng 的 BootLog](https://github.com/UniXNU/UniXNU-sheng/blob/main/package/BootLog.c)、[自动测试](https://unixnu.com/porting/log-capture) | 启动时保存上一轮记录，按构建标识校对日志，复位后检查 Fastboot 命令响应 | 本机有独立 unixnu 分区，尾部布局与 sheng 有差异。借用日志格式和验证流程，存储位置由本板清单分配 |
| [一加平板 Stage 0](https://github.com/yzddmr6/onepluspad-2pro-macos/blob/main/tools/boot-hook.py)、[安装与切换](https://github.com/yzddmr6/onepluspad-2pro-macos/blob/main/docs/INSTALL.md)、[dizi 的一次性选择](https://github.com/vildangil/UniXNU-Dizi-Ruan/blob/main/porting.toml) | 单份引导镜像保留 Android 内核，或利用 A/B 重试策略回到原系统 | 长期偏向前者。保留本机现有分区，日常测试用临时启动。A/B 成功标记和重试计数留给原厂更新及恢复流程 |

[本仓历史记录](../records/archive/current-2026-11-11.json) 中，八核版本曾完成一次间隔 35 秒的拔插，重连后 lockdownd 返回机型。旧版从内核返回固件曾依赖手动重插。七核 photos-v1 在拔线后通过 Wi-Fi 读过系统信息及实时日志。这三条记录对应不同会话。

[打包脚本](../scripts/pack_ios18_ufs.py) 同时写入 `root.usb` 和 `root.nativeusb`。在 [UsbServiceEnter](../package/MarblePkg/RootUsb.c) 的原生分支，固件保存校准值、终止端点传输、停止控制器并返回，跳过启动驻留核心的路径。八核模式仍使用固件提供的 RootStage 表、UFS 和返回入口。面板、时钟也转到内核服务，需连同 USB 一起测休眠。

主机复现了一个时序问题。初态为已连接，连续收到断开与连接，工作线程稍后运行。旧实现比较最终状态，调用控制器零次。修复后的测试记录为断开一次、连接一次。另一个问题来自 [待机逻辑](../package/MarbleCpuSleep.c)，原生模式缺少固件信箱，旧逻辑仍安排每秒检查。现按信箱存在且缺少中断通知的条件启用。功耗收益留给真机测量。

## 下一阶段的调试方案

下述为设计，包含待实现的手机端能力。目标是线缆断开后系统继续正常运行，重启目标由用户动作决定，崩溃后可恢复现场。

### 运行期与主机控制

1. 日常用 [Apple 日志服务](https://github.com/libimobiledevice/libimobiledevice/blob/master/docs/idevicesyslog.1) 和 IORegistry。扩充按需读取的状态，包括上次复位原因、启动阶段、掉线次数和错误计数。读日志失败时记录时间缺口。日志流静默且 Mac 仍保留设备记录的情况需要单独验证。
2. 需要操作手机时，沿用[本仓 SSH 实验](../scripts/pack_marble_usb_ssh.py)的本机回环监听、公钥认证与主机密钥核验。旧脚本依赖旧版暂存目录，本轮镜像未打入 Dropbear。新版本按开发配置选择服务，常规镜像关闭。建议用 launchd 按需启动受限助手，经 usbmuxd 转接，Wi-Fi 通道复用已配对的服务。主机端口绑定回环地址。
3. 把 [NativeResident.cpp](../package/NativeResident.cpp) 里已有的按键、触控、截屏处理拆成共用的板级函数。由受限助手检查客户端身份、操作、坐标和长度，调用专用接口。会话携带启动 UUID 和递增序号。重复命令返回执行结果，过期命令丢弃。断开或租期结束时释放远程触点。截图按需采集，日志队列满时报告丢失数量。设备空闲时等待事件，调试服务随会话结束而释放资源。

### 内核异常与日志保留

| 失效阶段 | 恢复路径 |
| --- | --- |
| 进入 XNU 之前 | 保存固件阶段、镜像标识和最后一条错误。引导失败时提供可见错误码与 Fastboot 入口。原生模式的 `MarbleRootUsbPrepare` 目前可等约 5 秒，另有约 500 毫秒交接等待。后续按 PHY 就绪和实际连接事件结束等待，单独测无主机冷启动 |
| 锁屏、拔线或用户空间服务退出 | 重新发现同一设备，重连后核对启动 UUID。按序号补取本次开机的内核环形缓冲，超过容量时报告最早可用序号 |
| XNU 进入 panic，故障核心尚可执行 | 在访问 USB、GPU、UFS 和常规日志函数之前，把首个故障原因、CPU、PC/LR、ESR/FAR、内核 UUID、会话 UUID 及有界消息尾部写入预分配内存。使用原子首写、长度校验、校验和与缓存清理，完成标记放在末尾。嵌套异常和其他核心跳过共享设备操作 |
| 所有核心失去调度，或 USB 与总线同时失效 | 此时同一个 DWC3 的实时会话会中断。用经过实测的独立看门狗恢复到 Fastboot，主机保留断线前收到的内容，下一次开机读取最近有效检查点。保留实体按键恢复入口 |

[当前 panic 入口](../patches/xnu-11417/arm64e.patch) 记录 512 字节消息，随后进入 [固件返回逻辑](../package/NativeResident.cpp)。模式 3 靠固件核心留守。模式 1 需要引导核心、其他核心停机、控制器和 DMA 交还、固件重新枚举。iOS 18 [构建脚本](../scripts/build_ios18_arm64e.py) 会移除源文件里的五秒显示等待和 Data 导出。当前路径在故障时还会访问驱动状态，若同一驱动持锁或总线挂起，返回过程也可能卡住。

**跨复位读回优先验证 RAM。** [设备树](../dts/marble.dts) 保留从 `0xB7000000` 开始的 1 MiB，ADT 的 pram 和 embedded-panic-log-size 也使用该区。[Bootstrap.c](../package/MarblePkg/Bootstrap.c) 每次清零，[PanicReader.c](../package/MarblePkg/PanicReader.c) 有读取原型。核对 XNU 已用区域、缓存属性和加载器覆盖范围，划分独立空间并在清零前复制上一轮记录。参照 [ramoops 对保留内存的要求](https://docs.kernel.org/admin-guide/ramoops.html)，用随机标记分别验证正常复位、看门狗复位、经 ABL 临时启动读取器三条路径。每次校验启动号和校验和，冷断电按 RAM 内容丢失处理。

**Android 内存布局与独立串口。** 实际装包的 [marble_live.dtb 对应源文件](../firmware/inputs/marble_live.dts)把 `0xA7000000` 开始的 4 MiB 分配给 ramoops。[BootShim](../scripts/build_pac_uefi.py) 在同一起点执行重定位，[UEFI 固件](../firmware/source/Resources/Configs/marble.toml)从 `0xA7100000` 占用 3 MiB。这段区域会在引导中被覆盖。Android 恢复现场应在进入这套固件之前读取。另一方面，设备树的标准输出指向 GENI UART `0x99C000`，速率 115200，8N1。若有可用的外露引脚，可验证一条独立于 USB 的早期单向日志通道，限制每次发送的等待时间。实机引脚、电平与时钟状态待查。

**持久化写入放在系统健康时。** [MarbleUfs.cpp](../package/MarbleUfs.cpp) 查找 `unixnu`，现有写窗口用于首块 RTC 校准，分区末尾预留 1 MiB，之前是按启动包容量定位的 Data 容器，当前为 240 GiB。照搬 sheng 末尾 32 MiB 的写法会与 Data 重叠 31 MiB。建议显式分配位于系统镜像末端与 Data 起点之间、经布局清单验证的独立日志区。升级固件与内核的三项窗口解析器并做越界、重叠和断电测试。保留两份交替记录，正文落盘后同步，再写带序号和校验和的提交头。启动时读取上一份有效记录。默认记录关键阶段和异常，密集采样按需开启。panic 路径跳过常规文件系统和 UFS 队列。

**看门狗必须单独验收。** [固件](../package/MarblePkg/RootUsb.c) 对驻留模式启用 32 秒恢复看门狗，原生模式跳过该分支。[内核线程](../package/MarbleBootWatchdog.cpp) 每秒调用一次喂狗操作。拟在原生开发镜像也设置启动超时，按启动阶段和实际调度进展喂狗，区分健康待机与卡死。休眠跨越超时值之前验证暂停、唤醒恢复和复位目标。USB 断开、Mac 休眠、日志静默都属于正常情况。

### 从 iOS 回 Fastboot 与 Android

**本轮的返回命令限于 RootStage。** [固件](../package/MarblePkg/RootUsb.c) 收到 `reboot-bootloader` 时写入并读回目标，发送应答后复位。该路径跳过 iOS 的正常关机流程，使用前结束写盘任务。八核正常运行时请用实体按键进入引导加载器，主机端用 `boot NAME --wait-for SERIAL` 等待。单独的 `fastboot` 命令停在引导加载器。两个命令里的 Fastboot 检查均要求 `product=marble`、`is-userspace=no`。[Android 的 fastbootd 文档](https://source.android.com/docs/core/architecture/bootloader/fastbootd)区分了用户空间 fastbootd 与引导加载器。

本机的 [RuntimeUsb.cpp](../package/RuntimeUsb.cpp) 有设置 PMIC SDAM 启动原因、读回、写 IMEM 和 PSCI 复位的实现。[MarbleRuntime18.cpp](../package/MarbleRuntime18.cpp) 中的 `marble-reboot-bootloader` 在启动时检查。XNU 的正常路径从 `bsd/kern/kern_shutdown.c` 同步并卸载卷，经 `host_reboot`、`halt_all_cpus` 到 `PEHaltRestart`。平台回调是接入点，需要核对已链接的回调及其调用阶段。Apple 诊断服务中的普通重启未验证目标系统。

建议的操作顺序如下。

1. 由已配对并获授权的开发助手或本机菜单选择一次性目标，绑定设备与本次启动。区分引导加载器、已验收系统和试用版本。拔线保留系统运行。另设明确启用、有截止时间且能取消的“拔线后重启”选项，以实际供电与连接状态确认拔线，过滤总线复位和短暂抖动。
2. 正常路径经系统关机服务完成进程退出、同步和卸载，复位之前写入并读回板级启动原因。读回失败时记录错误，保留实体恢复入口。传输层应答表示请求受理。主机用指定序列号的 Fastboot 响应，或已授权 Android 设备的 `sys.boot_completed=1` 判定到达。超时保留现场，交付命令每次执行一次。
3. 本机查询显示当前槽位 a，两槽均标记成功且可启动，`boot_a` 和 `boot_b` 各 192 MiB，Fastboot 下载上限 768 MiB。切换前需要核对现役镜像和 Android 版本。保留 A/B 成功标记与优先级，遵循 [Android A/B 启动约定](https://source.android.com/docs/core/ota/ab/ab_implement)。

### 单份 boot 镜像与离线选择

优先用原厂引导加载器临时启动验证菜单与回退，通过后考虑常驻安装。当前模板把超时设为零，启动项为 XNU。[UniXNU 菜单](https://github.com/UniXNU/UniXNU/blob/main/docs/reference/boot-configuration.md)支持 EFI、Linux 和 XNU。本地 [Boot.c](../ios18/source/package/UniXNUPkg/Library/UniXNULib/Boot.c) 的 Linux 入口要求 EFI stub。原厂 [Android v4 镜像](https://source.android.com/docs/core/architecture/bootloader/boot-image-header)还涉及引导加载器准备的 ramdisk、vendor_boot、设备树与启动参数。

本机 `cache/ios18-port/ufs-256/` 的两份历史备份都带 Android v4 头。逐项解包得到以下差异。此处记录备份时的状态，当前手机经 Fastboot 查询了槽位元数据。

| 备份 | 核对结果 |
| --- | --- |
| A | Linux 5.10.237，内核 42,284,332 字节，ramdisk 1,943,156 字节。内核含 ARM64 Image 头和 PE32+，机器类型 `0xaa64`、子系统 10、EFI 入口 RVA `0x20303e0`。v4 头内启动参数为空 |
| B | gzip 解压得到 XNUP、loader.efi、root.usb、root.storage 与 volume.img。按启动头计算占用 51,781,632 字节，分区尾部 AVB 记录却指向偏移 44,204,032，那里缺少 AVB0 标记。按实际载荷识别为 UniXNU |

A 的有效启动镜像按页对齐后为 44,240,896 字节，与本轮 XNU 临时包相加为 138,354,688 字节，相对单槽容量余 62,971,904 字节。这是磁盘空间估算。新引导代码、镜像签名、解压后内存和跳转时的重叠仍需分别核算。

- **选择时机。** [Bootstrap.c](../package/MarblePkg/Bootstrap.c) 在启动 UniXNU 应用前调用 `MarbleRootUsbStartResident`，USB 交接会暂停固件按键。将选择放在接管按键及改写硬件之前。默认按已验收目标启动，音量键进入选择页，保留实体按键进 Fastboot 的原厂入口。试用版本在跳转前消耗一次性请求，下一次启动恢复已验收目标。
- **Android 路径。** 优先评估一加平板式 Stage 0，在进入自定义 UEFI 之前保留原厂加载器传入的动态设备树、ramdisk 和厂商参数。按 [ARM64 启动协议](https://www.kernel.org/doc/html/latest/arch/arm64/booting.html)核对 x0、内存边界和缓存状态。另一路可复用本机 [Linux EFI stub](https://docs.kernel.org/admin-guide/efi-stub.html) 和 UniXNU 的 LoadFile2，但需要按 [vendor_boot 格式](https://source.android.com/docs/core/architecture/partitions/vendor-boot-partitions)重建厂商 ramdisk、bootconfig 与设备树。现有固件输入包含历史 initrd 地址与启动参数，每次都应从当次引导取值。两条路径均需验证 Android、恢复环境及原厂更新后的版本配套。一次性标志按本机 PMIC 所有权分配，原厂启动原因字段保持原用途。
- **XNU 路径。** 固定小型引导器与救援入口，内核、设备树、信任缓存和插件存放在 `unixnu` 中独立分配的两个版本区。每个版本带签名清单、平台、版本、长度及摘要。校验通过后选择候选，校验失败使用已验收版本。两份都失败时进入救援。需验证无主机、无网络、掉电、按键卡住、镜像损坏时均有返回路径。

### 缩短交付时间和热更新

本轮临时镜像为 94,113,792 字节，`fastboot boot` 发送整个文件。候选的内核为 60,882,944 字节，按 zlib 级别 6 压缩为 20,632,528 字节。插件包为 60,370,312 字节，同样压缩为 59,871,246 字节。这些数字是本地文件测量，实际耗时取决于 USB、存储和启动过程。

对照 `photos-v1` 与 `apple-usb-v1` 的运行插件，797 项中 796 项的内容和权限一致。差异为 NativeAdrenoMetal 可执行文件，大小 14,804,016 字节，压缩为 2,889,245 字节。文件 UUID 发生变化。按文件摘要复用资源优先于整包压缩。工具链及输入相同时核对构建可重复性。

1. **主机阶段。** 利用 `build --only kernel` 等已有编译缓存。默认采用八核 Apple USB。`verify --against current` 核对镜像并比较插件路径、权限、长度与内容摘要。新构建在本地清单记录整包摘要，交付时在请求复位前检查。热更新还需加入目标 ABI 与配套信任缓存的验证。
2. **手机在线更新。** 经已认证连接传输缺失文件到非活动版本，按块续传，校验整份签名清单及信任缓存，写盘同步后切换一次性选择。更新中断保留原版本。可重启的用户空间服务按依赖关系重启并检查健康状态，图形插件和系统进程按兼容性选择重新登录或重启。
3. **新内核。** 走受控重启和版本选择，保留上一份已验收内核。只有在同一启动会话核对内核、版本清单、卷和界面服务，并通过本机健康检查后才转为默认。无主机时也由手机完成确认。

## 建议的真机验收顺序

下表是计划，次数与时限用于发现回归。以七核版本记录相同负载下的耗时、唤醒和功耗，与八核配置复测。

| 场景 | 观测及通过条件 |
| --- | --- |
| 临时开机 | 主机开启日志接收，临时发送八核候选，75 秒内检查 UUID、八核和界面进程。失败保留日志，回到引导加载器后临时启动已验收版本 |
| 热插拔 | 亮屏、锁屏各 20 次，包含快速插拔、拔线 35 秒、切换主机端口、直连和扩展坞。记录 VBUS 状态、控制器回调、主机枚举到配对与首条日志的耗时和失败次数。以相同启动 UUID、每次可重新读取进程和日志为通过条件 |
| 断开和恢复 | USB 与 Wi-Fi 同时可见时拔线，分别测试网络中断、Mac 休眠、重新插线及日志服务重启。核对目标身份和丢失区间。用 `--via usb` 独立验收 USB 恢复，防止无线会话掩盖 USB 故障 |
| 资源占用 | 电池供电、接入充电器、日志打开与关闭分组。锁屏至少 5 分钟，测每分钟唤醒次数、空闲驻留、温度与电流，确认八核可调度、待机期间无信箱轮询和误复位 |
| 返回和试包 | 记录从请求到指定引导加载器可响应、镜像传输、开机到界面可用三段耗时。测试错误机型、fastbootd、断线与超时，核对主机操作次数和三个版本指针 |
| 故障恢复 | 专用测试镜像分别验证早期启动失败、内核异常、USB 控制器失效、调度停滞、跨复位标记及损坏记录。确认至少有一条独立复位路径，读回上一次启动号。故障测试须在存储保护和回退路径验收后进行 |
