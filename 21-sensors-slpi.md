# 第 21 版传感器链路工作记录

## 本轮变更

- 为独立 SLPI 增加 PAS 12 生命周期，使用原厂 `slpi2.mbn`，保留 `[0x88000000,0x89900000)` 装载范围。
- 增加 SLPI SMEM 分区 481/430 的 SMP2P 初始化，并使用 IPCC client 4 的信号 2 和 0。
- 增加 SLPI QMP load-state、RPMh 供电投票、PAS 认证与复位、SMP2P ready/fatal 等阶段统计。
- 增加独立 SLPI GLINK `IPCRTR` 实例和 QRTR net-id 2 链路，SSC 400 查询不再复用 ADSP 链路。
- USB 发布 `MarbleSlpiStatsV1`，同时保留 `MarbleSlpiV1` 的只读 SMEM 快照。

## 2026-12-20 最小采集镜像

以 `780d3b2d` 和现有本地移植为基础。第 20 版桌面镜像保留。独立镜像只用 RAM 启动，跳过系统卷、Data、UFS、显示和图形服务。固件持有一个 CPU，XNU 使用其余七个。进入采集后无桌面。构建和真机结果均位于外置盘 `outputs/UniXNU_marble/ios27_24B119/`。

- `scripts/pack_ios27.py --sensor-only` 使用独立的 `root.sensors`、`kernel.seed`、原厂双 DSP 固件及两个 24B119 信任缓存。SLPI 描述符位于 ROOTLOG1 + 16384，避开显示区。ADSP 和 SLPI 的装载与 PAS 元数据各自绑定对应镜像。
- `scripts/boot_marble_sensors.py` 现场复核镜像、设备 4865574、marble、原厂 fastboot 和下载容量，按需从 ADB 重启。只执行临时启动，自动读取 `oem sensors` 的 512 字节 MSN1 快照。第 6 版起固件约两分钟后自动回到 bootloader。
- 只接收匹配 SUID 的有效新事件。序列号、采样时间戳、传感器类型和数据长度独立校验。加速度、角速度、光照按原值的千分之一记录，距离单独记录 near、原始距离和准确度。状态帧、查询应答和订阅请求都不计为传感器样本。

## 真机记录

- `native16k-minsensor5` 主机审核通过。原厂 fastboot 接受镜像，USB 返回 pending，随后超时。未得到快照。已通过 RootStage 回到原厂 bootloader。
- `native16k-minsensor6` 在交接前分配 USB 缓冲区，返回固件时保留单个 USB 服务线程，增加诊断和超时恢复。真机取回 214 帧不同状态，SLPI 128 ms 就绪，GLINK IPCRTR 已连接，208 帧包含 SSC 400。四项 lookup 均回复，但 SUID 全空，事件数为 0。所有帧 UFS stage、reads、writes 均为 0。原始记录见 `device-minsensor6/20261220-125854/{sensors,late}.jsonl`。镜像 SHA-256 为 `830ff5b634c4be6f106ffe1a2a2d6aae0df0ddbce965c5bc833cf0c49f87d5d4`。

- `native16k-minsensor7` 增加 SLPI 独立 FastRPC 通道和对照查询。752 帧中通道已开，SSC 收到第 10 包后停滞，三个对照未收到回复。原始记录见 `device-minsensor7/20261220-130527/`。
- `native16k-minsensor8` 修正 QRTR 的 RESUME_TX 回程地址和确认载荷中的本机端点。真机采集 65.971 秒，719 个不同快照，30 轮共 370 个包，分别为 185 个 QMI 响应及 185 个查询事件。解码、队列和 GLINK 丢包计数均为 0。timer 返回有效 SUID，registry、resampler 和四个物理目标均为空。尚未发起物理传感器订阅，实际样本为 0。所有快照的 UFS 阶段、读、写均为 0。自动返回原厂 fastboot 后复核 product 为 marble。原始记录及核验见 `device-minsensor8/20261220-131059/{sensors.jsonl,verified.json}`。镜像 SHA-256 为 `eea4e62d42fa561bda67f9471688db234696204938aa1118a54fe91dbbb39ebb`。

- `native16k-minsensor9` 为独立 SLPI 配置两页 DMA，阶段 7，session 1，bank 6。FastRPC 在 INIT_ATTACH 收到 0x80000600，未进入监听器。65.978 秒内得到 721 帧和 370 个 SSC 包，timer 可查，registry、resampler 和四项物理传感器 SUID 仍为空。UFS 三项计数均为 0。核验见 `device-minsensor9/20261220-132120/verified.json`。镜像 SHA-256 为 `35305e20db2b2c592a0322a20202ee11a23618520de22dd9ca69189633ab3882`。

- 第 10 版只执行第一组并收到 0x8000040e。第 11 版允许继续尝试四组，756 个不同快照均未进入 init，末次 0x8000040e。第 12 版只改变 opaque 指针为低 32 位 IOVA，记录四次错误，均为 0x8000040e。68.002 秒、755 个不同快照、370 个 SSC 包，物理事件、UFS 三项和 GLINK 丢包均为 0。核验见 `device-minsensor12/verified.json`。原厂用户态和内核对照见工作区 `collaboration/CODEX_TO_GEMINI.md`。

- 第 13 版使用实例 90 的 QMI SERVREG 监听传感器进程，收到状态变化时确认事务。序号 34 已确认 UP，随后固定 PD 2、slot 左移 6，依次测试槽位与调用者 1/1、0/1、0/101。三次仍为 0x8000040e。746 个不同快照，370 个 SSC 包，四类物理事件均为 0。见 `device-minsensor13/verified.json` 和工作区 `collaboration/codex/g04/SLPI.md`。

- 第 14 版首次通过连接，序号 38 到达 init，42 到达 legacy open，46 收到反向请求 0x00020200。采用单映射、显式缓存维护，并在 attach 前用 handle 2 查询能力，129 项回写，4 项非零。两处变化尚未单独归因。此版只记录第一条反向请求，738 个不同快照，物理样本与 UFS 均为 0。见 `device-minsensor14/verified.json`。

- 第 15 版处理了 68 次反向调用。原始归档共 32 个文件、91254 字节。固件分两次读取 554 字节 sns_reg_config，再读 MTP、0、591，共 564 字节。原厂配置指定的输出目录在虚拟服务中不存在，10 次 stat 和 10 次 mkdir 均失败，随后 SLPI 报 fatal，阶段降至 −11。783 个不同快照，22 个 SSC 包，物理样本和 UFS 三项均为 0。设备已自动回原厂 fastboot。见 `device-minsensor15/verified.json`。

## 14:35 CST · minsensor16 四类事件已核验

第 16 版首次在 marble 真机取得四类数据。67.992 秒内接收 6234 个 SSC 包，内核通过校验的事件共 6144 个。USB 读取最新快照，去重后保存 1412 个样本，加速度与陀螺仪各 705 条、光照 1 条、距离 1 条。SLPI 阶段 13，无 fatal，解码、队列、QMI 错误、GLINK 丢包和 UFS 三项均为 0。14:34:48 已复核自动返回的原厂 fastboot，序列号 4865574，product 为 marble，is-userspace 为 no。

加速度向量有 262 个不同值，模长中位数约 9.722 m/s²。陀螺仪有 26 个不同值。光照只收到 0，距离只收到远态，未验证明暗或近远切换。USB 在序号 1474 到 5860 之间中断 10.102 秒后恢复，日志并非全部 DSP 事件。

第 16 版保留原厂归档不变，运行时配置仅保留版本 12、MTP、子型 0、SoC 591，并将输出改为 /ram/sensors/registry/registry。缺少可信值的板型字段和属性文件没有提供。384 KiB 数据池只在 CPU 侧，DSP 仍限原来的 16 个 4 KiB 页，未打开手机 persist。首次反向调用后采集轮询间隔降为 4 ms。共处理 1163 次反向调用，枚举和打开 JSON 各 31 次，读 87823 字节，创建内存文件 174 次，写入 88488 字节。registry、resampler、timer 均已找到，四项 SUID 与订阅掩码均为 0xf。

反向服务有 13 次非零返回。最后一次为方法 19 返回 2，路径指纹 0xd6f7 与原厂 SLPI 字符串 0x5bdbec 的 /sys/class/mi_display/disp-DSI-0/panel_info 相符。0x5e6f50、0x5e6fa0 有 TCS3701 的对应日志字符串。仅为指纹候选，尚不能据此解释光照为 0。本机离线设备树启动参数指向 m16t_36_0d_0b_dsc_vid，不能套用固件中的 l9s 面板名。

[真机核验](../../outputs/UniXNU_marble/ios27_24B119/device-minsensor16/verified.json) · [样本 CSV](../../outputs/UniXNU_marble/ios27_24B119/device-minsensor16/samples.csv) · [原始快照](../../outputs/UniXNU_marble/ios27_24B119/device-minsensor16/sensors.jsonl)

镜像 SHA-256 为 `7b79cb20d0f085fa5088a947511a6b19f35cbf795c0af10635abcf0b6910df34`。

## 下一步

保留 minsensor16 为四类事件的基线。后续在有明暗变化和遮挡的条件下验证光照和距离，核实 TCS3701 面板信息与上报字段。尚未接入完整 iOS 服务。

## 离线验证

- SSC 协议和独立 SLPI 模拟收发通过，覆盖两种报告、三轴、光照、距离、异常数据、断线重连、默认和全量查询、限次重试。原厂 ADSP 25 段和 SLPI 22 段逐段校验通过。修改 Data、标记、SLPI 描述符或压缩数据的样例均被拒绝。
- Android 只读清单 `sensor-work/android-sensor-names.txt` 显示 BMI26x、TCS3701 和小米距离服务。离线 `scripts/prepare_marble_sensor_registry.py` 读取原厂 vendor 配置，生成 `sensor-work/registry/vendor.bin`，共 32 个文件、91254 字节。只读目录查找、边界与原始字节比对测试通过。该包不含手机 persist 或设备校准数据。第 15 版起 SLPI 已从包内读取配置。


## sensors21 desktop sensor integration (2026-12-20T15:40:08.633533+08:00)

- Candidate `native16k-sensors21` passed the host candidate check and the加严 host audit. Image SHA-256 is `9dc64bd5740d9c9d698e15a07c6c7830f87f2ca5273d825b338d3ddca8b041df`.
- Issued `fastboot boot` only. RootStage handed off to XNU at `2026-12-20T15:34:37.205971+08:00`. No flash, erase, format, slot change, or Android partition access.
- USB diagnostics held one boot session with 8 XNU CPUs, USB stage 12, SLPI stage 13, SSC service 400. Thirty-five snapshots were written to `outputs/UniXNU_marble/ios27_24B119/device-sensors21/sensors.jsonl`.
- `MarbleSensorHidV1` created mask is 15. Reports are accel 5659, gyro 5659, ambient light 5, proximity 2. All four HID submit return codes are 0. SLPI service count is 8.
- CoreMotion probe was attempted as the mobile user using the pinned SSH key at `10.0.0.106:2222`. The endpoint refused the connection, so CoreMotion API samples remain unverified. HID reports are not counted as CoreMotion samples.
