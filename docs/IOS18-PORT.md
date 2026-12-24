# marble · iOS 18.7.11 · 22H384

执行 `./marble` 查看实际版本。27.2 共用板级驱动、NativeMetal 清单提交和 DPU 缩放直出，七核 RootStage 通过桌面和 Wi-Fi 验收，八核 apple-frame 通过 USB 配对和界面进程验收，构建和验收见 [iOS 27.2 移植记录](IOS27-PORT.md)。18.7.11 以 `apple-usb-v1` 为基准，默认采用八核 XNU、Apple USB、120 Hz 和双环抢占。七核 RootStage 调试配置见[调试与恢复](DEBUG.md)。

用户确认 `hwdec-v16-rootstage` 可开机，报告调暗、调亮时闪屏，休眠后点按反复闪烁、唤醒困难。原包带旧 EFI 与蓝牙连接代码，视频固件依赖 Data。重建后真机开机通过。包内同步面板高速亮度命令、USB 恢复与蓝牙会话管理，带入 `vpu20_4v.mbn`，移除触觉诊断任务。

下表按功能保留真机结论。开机验收覆盖系统界面进程，各功能沿用注明的测试范围。

| 功能 | 已观察到的结果 | 下次验证 |
| --- | --- | --- |
| 启动与存储 | UFS 启动，Data 容器 240 GiB。安卓升级后验证 `data240-usb-v1`，在原有约 256 GiB 的 `unixnu` 分区内迁移 64 GiB APFS 容器，保留卷 UUID。离线检查与回读通过，八核、SpringBoard、backboardd 和 USB 日志正常。`com.apple.disk_usage` 报告总容量 257698037760 字节、当时用户可用约 218.2 GiB。旧包回退须按[当前布局](WORKSPACE.md#data-卷与临时启动包)重新打包。RootStage 可读内核日志。`ufs-v3` 真机开机通过：32 槽写合并请求列表、GIC SPI 265 中断、Auto-Hibernate 8（`AHIT=0xc0a`，10 ms）、零拷贝 PRDT、固态介质与 1 MiB 传输声明、16 份并发缓冲池（根卷 256 KiB / Data 512 KiB）与写缓存生效（峰值 25 并发槽、32.1 万次零拷贝、根卷池等待由 12437 降至 214、中断超时由 3234 降至 138、Data 读均耗时 133 us、写均耗时 32 us、零毒化）；SM7475 `apps_smmu` 无硬件 ATOS，默认保持 bypass。`ufs-v4` 优先注册 Data 卷占用 `disk0`（对应 `MobileGestalt` `NANDSize`）并在 `vfs_getattr` 为根卷及 SystemOS 联合挂载镜像 Data 容器总容量与空闲空间、保留根卷自身已用块数，扩容前实测通过（内核累计 2962 次映射零报错，`data_total=64.00 GiB`、`data_avail=46.89 GiB`，用户确认系统设置显示已用 16 / 69 GB） | 按需验证 SM7475 Stage-1 一致性（`marble-ufs-coherent=1`）与长时待机功耗 |
| USB 与调试 | 24C101 休眠恢复时处理 DWC3 复位超时，注销中断时等待回调结束。复测通过多轮断电恢复和主机配对，详见 [27.3.1](IOS27-PORT.md)。历史八核版本曾在断开 35 秒后重连并读取机型。Apple USB 曾配对并运行 SSH。本轮主机复现快速拔插丢失断开事件，修复后回归通过。apple-usb-v1 真机记录显示 SpringBoard 与 backboardd 已运行。apple-usb-rebuild-v1 真机临时启动通过，配套内核 UUID 匹配，八核和两个界面进程已核对，USB 与 Wi-Fi 在线，USB 实时系统和内核日志可读。两次 Apple 诊断重启均返回 RootStage，分别验证 `reboot-bootloader` 进入 Fastboot 和固件阶段 `reboot` 回到 Android 17。后者经 USB ADB 读取机型 marble 与 `sys.boot_completed=1`，可执行 shell 命令。加入 Apple 有线及无线日志接收、按需归档和启动会话核验 | 分别测锁屏、拔插、无线接续与无主机待机。独立验证复位和日志保存 |
| 系统壁纸 | [24C101](IOS27-PORT.md) 真机生成 11 个锁屏壁纸分区，十个本地扩展读到中文名称 | 壁纸分区中文标题 |
| NativeMetal 与 GLES | [24C101](IOS27-PORT.md) 集成 v135 预编译着色器、管线归档、函数特化复用和 backboardd 共享缓存。sheng 移植版接入硬件 VBlank、两阶段锁存和 A725 温控调频，主机测试通过。相册多图滚动流畅。24C101 使用 sheng 的 GMEM 结束指令，显示端按实际扫描缓冲区同步 GPU 写入。桌面、Safari、设置可渲染，动态条纹和游戏字体修复。v13 强制 SYSMEM 后出现闪烁和发热，v14 恢复 GMEM、程序复用及 IOSurface 围栏等待 | Arcaea 实际游玩核对丢字、Sky 音符和闪烁，复测 PiliPlus 画面 |
| 视频 | v7 播放 H.264、HEVC 8 位 1080p60 和 HEVC 10 位 4K30，PiliPlus 729 帧零丢帧 | VP9 实际解码和连续切换视频 |
| Infuse 8.3.5 | NativeMetal 按本地文件读取 MetalFX 传入的无协议绝对路径，恢复 `MFX_Scale` 和 `MFX_Sharpen`。真机 H.264 1080p 播放 1249 帧，解码零丢帧，用户确认画面和声音正常。手机使用移除 InfusePlus、跳过 CloudKit 初始化的本地测试包 | 在 Infuse 中验证 HEVC 和连续切换视频 |
| 音频与触觉 | perf-v2 两轮熄屏恢复后游戏有声。内核自检可振动 | 主动锁屏后播放、系统触觉入口 |
| 显示与电源 | 标准与放大视图、自动锁屏、调频有真机记录。高速亮度写入通过主机回归测试。24C101 修复休眠计时与唤醒定时器，静止桌面实测每秒约 30 次翻页。[24C101](IOS27-PORT.md) 真机确认时钟展开通知中心和本机 Spotlight 搜索可同时使用，系统圆角按面板 70 px 换算为 25.5 pt | 观察自动调暗、点按回亮、深睡后触摸和实体键唤醒。验证电池统计，接入环境光与原彩 |
| 网络与蓝牙 | Wi-Fi 关联、DHCP、睡眠恢复收包。photos-v1 断开 USB 时，Mac 通过 Wi-Fi 使用 `ideviceinfo -n` 读取设备信息、`idevicesyslog -n` 接收实时系统日志。鼠标可配对和重连，AirPods 出盒掉线 | 蓝牙音频、键盘及多设备连接 |
| 界面 | 24C101 横屏采用着色器旋转，灵动岛底层合并场景几何通知。手动锁屏可触发 SpringBoard | 键盘右缘裁切、照片墙纸添加、横屏显示 |

NativeMetal 主机测试中， `test_iosurface_active_ro_then_rw_shadow_fallback` 在 `05b23e9` 与 `3ecd503` 均触发 `yShadow` 断言。PM4 单测通过，额外解码比对需要 `cffdump`。
