# marble iOS 27.3.1 24C101

24C101 八核 Apple USB 真机通过蜂窝数据验收。升级包在合并系统启动清单时加入 `marble-cellular --network-only`。关闭 Wi-Fi 后，configd 选择 pdp_ip0 作为 IPv4 和 DNS 主服务，酷安和 mobileassetd 均建立蜂窝连接。

工作分支为 `os27`。设备仓从 `main` 的 `7a0d68ff` 分出，`2ec5e50e` 为 27.2 初次启动记录。工作区命令使用 `./marble os27`，本机安装记录位于 `outputs/UniXNU_marble/ios27_24B119/os27/boot/installation.json`。系统卷切换后，默认状态、启动和验收入口也读取该记录。

| 命令 | 用途 |
| --- | --- |
| `./marble os27 build` | 构建 NativeMetal、预链接内核、固件和运行包 |
| `./marble os27 verify` | 离线核对启动包、CPU 分配、Data 布局、运行包与信任缓存 |
| `./marble os27 boot` | 从 Fastboot 临时启动八核 Apple USB 候选，检查内核与界面进程 |
| `./marble os27 check` | 通过配对的 Apple USB 核对内核、八核和界面进程 |
| `./marble os27 --slot apple-console boot` | 八核 Apple USB，屏幕显示 XNU 启动输出 |
| `./marble os27 --slot board-metal boot` | 七核 RootStage，核对 Data、界面进程、GPU 和面板时钟 |
| `./marble os27 --slot apple-native boot` | 八核 Apple USB，按当前目标配置画布与 DPU 直出 |

## 24C101 系统壁纸

表情符号预览触发 PosterBoard 安装请求，MobileAsset.SystemApp 目录返回 HTTP 403。系统卷的七个壁纸应用包含十个 PosterKit 扩展。构建时从各应用的 Extensions 目录提取签名扩展，启动时从本机系统卷补齐万花筒纹理，统一挂载到 ExtensionKit，隔离同名嵌入扩展与系统占位包。LaunchServices 使用 v9 标记重建扩展索引。launchd 的 AppExtensions 表按挂载路径记录可执行文件和 Info.plist，供 PosterBoard 启动扩展。

构建脚本从 24C101 系统卷生成四组壁纸，按 393 × 852 点、3 倍比例统一资源路径和清单。运行包使用独立目录 `wp24C101`，默认壁纸 7565 的 Background.ca 和 Floating.ca 各含 main.caml。扩展与壁纸集合的语言目录随资源发布，CoreFoundation 按目录选择 .loctable 中的对应语言。动态模板由 PRUpdater 生成。壁纸扩展按签名标识和可执行路径匹配，读取同一用户的 PosterBoard 主机权限，PosterKit 验证 com.apple.runningboard.posterkit.host。

真机 PosterBoard 生成 11 个锁屏壁纸分区。表情符号 12 项，万花筒 9 项，天气 3 项，天文 6 项，团结 14 项，彩虹 6 项，收藏 3 项，颜色 9 项。十个本地扩展的显示名称均为中文。分区标题匹配五个扩展内部名称时，PRSPosterGallerySection 从对应扩展的 InfoPlist.loctable 读取 CFBundleDisplayName。

## 24C101 图形与显示测试

设备仓与 NativeMetal 采用 `os27` 工作树。使用 `./marble os27 --slot board-metal-24C101-gpu135-poster-titles build` 构建。A725 的系统着色器由 `nm_air_precompile_v135` 生成。显示驱动按 VIG0 读回值启用 UBWC4，核对压缩数据和元数据范围。GPU 读取两条队列的完成进度，按显示缓冲区映射检查重叠写入。SMMU 支持 2 MiB 块和 64 KiB 连续页。

图像提交版按本批引用查找 IOSurface 和托管缓冲区。大批量提交按根资源和内核句柄去重，合并写入权限，保留冲突时的缓存维护。使用 `./marble os27 --slot board-metal-24C101-gpu135-poster-titles boot` 临时启动。RootStage 通过 `reboot-bootloader` 进入 Fastboot，设备处于引导加载器时执行 `fastboot boot`。设备处于 iOS 时使用同一镜像的 `reboot` 子命令，电脑经配对 USB 进入 RootStage。设备进入 Android 时，电脑通过对应序列号的 ADB 请求引导加载器。

图形代码以 UniXNU-sheng 7ef6081、NativeMetal 349bfcf、GopFramebuffer 53f49cd 为基准。A725 的单采样绘制按上游规则选择系统内存或 GMEM，运行时和预编译器使用同一采样模式。着色器优先读取随包发布的 AIR 缓存，应用可读取 backboardd 的 air-v3 目录。DPU 使用 INTF1 VBlank 中断和两阶段锁存，同布局帧更新缓冲区地址。显示入口每帧提交一个合成层。GPU 使用 7 档频率，调频依据包括 GMU 忙碌计数、触控、显示围栏及 TSENS0 第 14、15 通道温度。

多图版沿用板级内核和传感器改动。内核以 IOMFBNumLayers 声明单层扫描输出。24C101 的 backboardd 使用着色器旋转画面。灵动岛底层按场景坐标更新位置，关闭位置调整动画。NativeMetal 采用上游的采样器、纹理 swizzleKey 和 b3a8 平面布局。相册反馈多图滚动流畅，部分缩略图呈绿色或紫色。颜色修正版按 Metal 格式区分原始双平面与 RGB 视图。0、500、505、520、525 通过 NEON 转换并按 IOSurface 更新标记复用，显式分量视图走硬件采样。合成器采用 sheng 的视口、裁剪、模板遮罩、GMEM 结束指令和多颜色附件路径。A725 的短滤镜优化限于单颜色附件且无需载入原内容的渲染。显示端在查询 GPU 写入进度前选定映射，异步唤醒沿用该帧选定的 UBWC 或线性缓冲区。着色器编译沿用工作线程池。

缓存版沿用 v135 预编译库，接入 NativeMetal #107 的管线归档和函数特化复用。backboardd 在共享目录可写后重试磁盘缓存。GPU 抢占寄存器写入被丢弃时清除错误并重试，显示队列强制回收失败时释放转交状态。

主机检查使用 `python3 scripts/tests/check_ios27_power.py` 和 `python3 ios18/sources/GopFramebuffer/Test/check-fence-wait.py`。真机临时启动使用 `./marble os27 --slot board-metal-24C101-gpu135 boot`。验收读取 `NativeUbwcMode`、压缩翻页、解码错误、写入阻塞和超时计数，保存至槽位内的 `display-latest.json`。真机通过内核 UUID、八核、SpringBoard、backboardd 与 1179×2556 缩放直出检查。UBWC 模式 2 生效，启动采样中压缩翻页持续增长，GPU 提交和 UBWC 解码错误为零。启动时出现一次 135 毫秒的写入阻塞，随后唤醒。地图平移缩放、图库快速滚动和图片信息流分别采集前后计数与帧耗时。

## 24C101 休眠、USB 与功耗

从 v127 蜂窝版构建的功耗修复版使用 `scripts/build_ios27_power.py`。真机通过八核、Apple USB、SpringBoard、backboardd 和蜂窝进程检查。

- 保留休眠路径的 ARM64 汇编改用换行分隔指令，恢复计数频率读取、定时器使能、WFI 与 SEV。单调时钟由固件时间与持续运行的计数器提供。启用无线网络中断合并，实测短休眠约 0.7 秒。
- USB 唤醒时，AppleUSBXDCI 的短轮询会记录 CSFTRST 超时。板级驱动继续等待硬件复位，卡住时恢复中继器与 PHY。IRQ 165 在工作循环拆除时进入 IOFilterInterruptEventSource::signalInterrupt，触发空指针 panic。注销时屏蔽中断并等待正在执行的回调结束。复测经历 44 次 USB 断电，主机恢复配对与读取。短休眠期间主机会暂时失去连接。
- 显示驱动按触摸与提交负载调整翻页等待。静止桌面每秒约 30 次翻页，面板维持 120 Hz。蓝牙关闭的构建使用 24C101 有线音频插件集，移除音频重试注入。

### 24C101 通知中心、搜索与电源管理

系统圆角取自 `profiles/marble-display.toml` 的 `corner_radius_points`。打包时写入设备树 `product/display-corner-radius`，[marble Android 设备配置](https://raw.githubusercontent.com/Evolution-X-Devices/device_xiaomi_marble/cnb/overlay/Frameworks/res/values/dimens.xml) 的上下软件圆角均为 70 px。按面板宽 1080 px 和画布宽 393 pt 换算为 25.47 pt，取 25.5 pt。缩放为 3 倍，画布为 1179×2556。24C101 的应用启动与切换器另从 SBHDisplayCornerMetricsForScreenType 取值。内屏 UIScreen、SBDeviceApplicationSceneViewController 和 SBFluidSwitcherViewController 共用面板圆角配置。

内屏的灵动岛收起时宽 94.67 pt、高 36.67 pt，距顶边 4 pt。SpringBoard 在活动窗口下放置常驻黑色圆角底层，使用内屏固定坐标，触控交给系统活动界面。UIKit 和 SpringBoard 按屏幕短边居中预留这块区域。分区状态栏高度为 44.67 pt，竖屏左右各留 17 pt，横屏沿用系统边距。

24C101 展开秒表时曾出现全宽黑色背景，系统记录的活动高度为 84 pt。MarblePhoneUI 通过 `SBSystemApertureSettings.backgroundBlurEnabled` 关闭全宽背景模糊，保留 `_configureVariableBlur` 创建视图和处理动画的流程。

- 真机启动清单移除 photoanalysisd、mediaanalysisd 和 mediaanalysisd.service，保留 assetsd、cloudphotod 和照片文件。图库场景、人脸和媒体语义分析停用。
- 墙充熄屏时 powerexperienced 多次在工作线程退出时崩溃。24C101 的 _pthread_exit 在 TSD 析构后调用 _os_semaphore_dispose，semaphore_destroy 失败触发断言。MarblePowerThreads 在该进程的线程析构时释放缓存信号量的发送权，由 XNU 的 semaphore_no_senders 回收对象。主机回归入口为 `scripts/tests/check_ios27_power.py`。两次临时启动中，解锁与熄屏期间电源进程保持原 PID，旧版退出崩溃未复现。Mac 连接时 mobile_assertion_agent 持有 com.apple.iTunes 防休眠请求，熄屏样本属于连接主机的运行状态。Apple SMC 写入与充电时长预测仍报错，长时墙充待测。

## 24B119 界面和无线网络修复

本轮源码采用 1179×2556 画布。以下为实现进度，实机效果待确认。下文的 1080×2400 数据属于早期镜像。

- NativeMetal 在 A725 上按实际采样数分配纹理和堆，着色器缓存保留采样掩码。允许更换像素格式的视图使用可重解释的布局。三次滤波交给纹理单元。无边记日志中加载多个颜色附件时，绘制提交返回错误，符合条件的单采样通道改用系统内存绘制。
- 编译队列保存调用时的描述符，完成回调在队列外运行。DPU 等待的写入完成后，由 GPU 退役事件唤醒显示服务。合成器反复使用的独占整帧缓冲区使用合并写入，释放前恢复缓存属性。
- Wi-Fi 按无线电扫描开始和完成事件管理请求，补扫新请求中的频道。Apple80211 扫描结果与信标缓存分别维护每个调用进程的读取位置。设置首页使用 WiFiKit 的 CoreWiFi 状态监视器。
- locationd 启动期间出现队列重定向崩溃，改用 LocationSupport 的独立服务队列。maild 初始化 CloudKit 镜像时因 SecTask 查询失败退出，邮件会话标记同步改用 EmailDaemon 的 iCloud 键值存储，保留磁盘上的镜像。

原生画布 `apple-native` 从当前工作区构建，镜像摘要 `30135505`，内核 UUID `493c7cfe-5587-3f99-b350-52e9917649be`。按 [分辨率调研](DISPLAY-ADAPTATION.md) 清理屏幕分类、状态栏、圆角、传感器区域及应用界面覆盖；保留单画面显示合成和面板休眠。启动前迁移画布偏好并刷新 MobileGestalt 缓存，迁移测试覆盖写入失败、旧偏好备份和重复启动。真机通过 Apple USB、八核和界面进程核对；实际画布 1080×2400，DPU 直出 1034 次，GPU 清单提交 1408 次，缩放锁存、拷贝、GPU 错误和界面进程退出均为零。默认入口从 `os27/current` 续接通过验收的候选。用户报告可见布局异常，具体表现待补充；后续围绕原生显示参数定位。

## 整板移植

`board-metal` 和 `apple-usb` 共用板级源码、24B119 头文件、XNU RELEASE 内核和 NativeMetal。七核调试用 `./marble os27 --slot board-metal boot`，八核默认使用 `./marble os27 boot`，对应最近通过验收的候选，当前为 `apple-native`。每个槽位保存各自的 `kernel.macho` 和运行包。蓝牙关闭。

- UFS 启用 32 槽队列、中断、零拷贝和自动休眠。SM7475 与 18 保持相同的 SMMU 默认旁路。Data 优先发布，实测挂载 257698037760 字节。
- 24B119 使用已初始化的 IODTNVRAM 服务，提供物理 MPIDR 中断入口。共用 CPU 电源、休眠、触摸、按键、背光和电池驱动。
- 运行包加载共用 MarblePhoneUI、MarbleIdlePolicy、屏幕几何配置和 VPU2 固件。27.2 排除 22H384 专用的 QuartzCore 地址。真机观察到音频 DSP、触觉端点和视频设备就绪，VideoToolbox 服务注册成功。扬声器听感、触觉力度、实际解码和持续休眠唤醒需单独验收。
- Wi-Fi 使用共用 ath11k。24B119 连接请求为 656 字节，关联完成事件为 540 字节，BSSID 事件为 28 字节。修复后自动关联成功，DHCP 各收发两包，IPv4、IPv6 双向通信正常。
- 七核包 `4dc2ef0b` 检测到首帧用时 50.22 秒。面板 119.13 Hz，缩放锁存 673 次，清单提交 525 次，GPU 和清单错误、界面进程退出均为零。面板频率与应用绘制帧率分别统计。

### 屏幕唤醒

`apple-unified` 的保留休眠路径在共享中断 240 到达时读取触摸 GPIO 的待处理位，侧键走 PMIC 513。面板退出睡眠并成功点亮后，DPU 释放待显示帧。点亮失败时恢复暂停状态，背光驱动按 16 毫秒间隔最多重试两次。新锁屏请求取消回亮。

主机回归覆盖背光重试、锁屏打断和后台唤醒。真机待核对触摸、实体键唤醒及亮屏后首帧。

### 八核 Apple USB

12 月 17 日 15:20 至 16:59，Mac 的 02114000 端口共记录 11 次手机硬件连接丢失。16:59:35 端点 0x81 报事务错误，随后端点 0 读取 18 字节设备描述符返回 0 字节，枚举失败。主机记录定位到 USB 链路，手机端触发条件待核对。

USB-C 控制器回复超时后，驱动最多补读三次状态。查询失败时清除过期的连接状态，下一次插拔通知重新启动协商。主机测试覆盖丢包、持续忙、延迟回复和重新连接。

八核 `apple-queue` 镜像 `2092ef08` 修复旧请求被替换后队列停顿与验证表占满时覆盖队首。14:49:06 在 1125×2436 画布观察到 3312 次直出、锁存和回收，2336 次清单提交，拷贝路径、超时、映射和清单错误均为零。缩放模式切换待复测。14:49:22 通过 Apple 诊断服务请求重启，USB 随后离线，90 秒内未见 RootStage 或 Fastboot。

八核 `apple-restart` 镜像 `28141bcd` 接入 24B119 平台的正常重启回调，共用 NativeResident 的处理器与 USB 交还流程。用 `./marble os27 --slot apple-restart boot` 临时启动，`./marble debug probe` 查询直出和超时计数。运行该内核后，`./marble os27 --slot apple-restart reboot` 通过配对的 Apple USB 请求正常重启，等待 RootStage 和目标 Fastboot，临时启动指定镜像。14:54 真机启动后有 1951 次锁存，拷贝和超时均为零。诊断重启再次超过 90 秒，主机未见 RootStage。此路径处于故障排查阶段，暂勿重复调用。

真机卡顿记录。14:31:50 设置应用将画布从 1290×2796 切换为 1125×2436，以 magnify mode 请求重启桌面。backboardd 退出码为 0。14:32:01.813，IOMFB 交换 25077 等待 5 秒超时，SpringBoard 主线程同期停顿 4.83 秒。两个内核日志窗口均未见首次 GOP 传输记录，窗口间隔 4.68 秒。八核验收需分别核对 DPU 锁存、拷贝路径、超时和实际交互。

当前 `apple-frame` 镜像 `16d348f2` 使用 24B119 额外的全屏缩放尺寸，补齐 GPU 显示客户端无法接收缩放帧时的启动画面拷贝和队列完成通知。真机显示服务在内核时间 74.52 秒启动，92.19 秒首次锁存条件满足后 USB 开始初始化，92.25 秒进入阶段 12。主机配对通过，内核 UUID 为 `f4fb36c9-7dda-371c-9d0d-3e78769a2e54`，八核、SpringBoard、backboardd 通过核对。IOMFBDisplayRefresh 上下限均为 35791394，对应 120 Hz。该轮未测应用帧率。


24B119 的 AppleUSBXDCI 采用独立寄存器布局。原生成头从槽位 168 开始声明，引导时调用通用 IOService 初始化导致控制器的工作循环和事件源为空。版本专用方法转发至原控制器，恢复初始化、电源管理和工作循环。主机从候选设备树读取芯片标识，匹配 24B119 的 USB 地址。

镜像 `7f937dec` 的 USB 枚举通过，主机读到 27.2 和 24B119，桌面启动受阻。候选 `a9e6c33e` 在显示缩放首次锁存后发布控制器，最长等待 30 秒。真机诊断服务报告八核，SpringBoard PID 30、backboardd PID 65。内核时间 104.06 秒 USB 硬件就绪，104.59 秒显示服务启动。123.22 到 128.27 秒三次传输返回 `kIOReturnNotReady`，字节数均为零，134.33 秒 Apple USB 控制器发布。主机通过 USB 读取内核日志，桌面验收失败。

`apple-handoff` 候选 `d2f5b1ba` 将 USB 硬件初始化与控制器发布一起放入启动线程。显示传输失败时在原错误行中附带 DPU 状态、直出次数和回退次数。真机在 USB 硬件初始化前出现三次 kIOReturnNotReady，DPU 状态 0x80000003，直出与回退计数均为零。七核镜像的显示数据独立记录。

### 启动耗时

`scripts/build_ios27_core.py` 从 24B119 的编译记录重建 962 个 LTO 输入，复用 18 的原生页面摘要缓存。使用只读挂载的 24B119 SystemOS 运行 `scripts/ios27_dyld_pages.py` 可重建摘要表。生成时逐块核对原始签名目录，加载时按系统组件身份和完整表摘要匹配。失配时按原始内容重新计算。

同一七核镜像首次启动 83.16 秒，生成 41 份缓存。复用时 47.14 秒，命中 41 份，722 个运行文件全部复用。计时从 Fastboot 返回成功开始，检查间隔约三秒。Wi-Fi 修复版的 UFS 在内核时间戳 36.54 秒就绪，launchd 在 37.30 秒进入共享区域。后续提速重点为内核启动前的固件阶段。

## 构建材料

本机输入目录为 `outputs/UniXNU_marble/ios27_24B119`。保留 `ipsw/24B119`、`tree/build/xnu`、`kernel.layout.json`、v49 各组件及 `os27/runtime`。重组运行包时以只读方式挂载 `141-08279-215.dmg` 到 `/Volumes/RaveB24B119.N104OS`。构建脚本逐个检查 v49 的 720 个文件。

公用固件、面板、设备树、资源打包和 USB 工具来自设备仓。系统差异位于 `profiles/os/ios-27.2-24B119`、`patches/DarwinBoot`、`patches/XnuPrelink/ios27-24B119` 及 27 专用脚本。XNU 12377.121.6 保留 24B119 的非 LTO 输入、系统专用接口和固件对象。构建时保留 `marble-boot`、`marble-gpu` 的编译记录和生成头、`board-release.exports`、`xnu-work` 及 `tree/build` 下的链接输入。`aligned-metal` 保留早期共用 GPU 实现。旧版 GPU 缩放包可用 `./marble os27 boot --slot daily-metal` 启动。移植初版可用 `./marble os27 boot --slot native-metal` 临时启动。原版 v49 AdrenoMetal 与 Turnip 保存在 `resident`，可用 `./marble os27 boot --slot resident` 临时启动。

## 共用 GPU 驱动

`scripts/marble_gpu_sources.py` 为两个系统选择同一组板级、Adreno、SMMU 和 GOP 文件。`scripts/build_ios27_gpu_kernel.py` 使用 24B119 的头文件与编译记录重建驱动，保留该版本的原始类绑定、IOSurface 和 IOAV 适配。显示设备的第二段内存用于 PurpleGfxMem。面板命令由 `scripts/marble_panel_commands.py` 从共用固件生成。

NativeMetal 使用默认提交接口。方法 19 和 21 提交固定长度与可变长度清单，方法 20 查询缓冲区代次。DPU 从合成缓冲区读取画面，QSEED 负责缩放。验收检查实际锁存、缩放尺寸、提交清单、内存一致性、画面回收和面板时钟，GOP 拷贝数独立记录。

`os27/air-cache-system.nmpack` 收录 24B119 系统卷 300 个 Metal 库中生成的 9,017 条 A725 缓存，共 35.06 MiB。5 个库触及编译时限，已返回统计的库共报告 2,551 项预编译失败。明细见 `os27/air-cache-system.json`。共用安装程序核对运行包摘要和插件路径，匹配时跳过逐文件解压。可通过 `marble-addon-sync=1` 强制同步。

## 早期共用 GPU 验收

临时镜像 `d328ee17` 在七核、240 GiB Data 上启动，内核 UUID 为 `b946310d-d695-3068-9ef3-f7b04f347a0e`。SpringBoard 与 backboardd 运行，搜索页和键盘可见。验收记录 1,119 次清单提交，691 次缩放锁存，GPU 错误、清单错误、GOP 拷贝和界面进程退出均为零。双环发生切换，设备与自有缓冲区一致性均启用。

DPU 从 1125×2436 缩放到 1080×2400。面板实测 119.91 Hz，另一次 6.88 秒采样记录 571 次缩放锁存，平均每秒 82.98 次。分项计数依次采集，读取期间画面持续更新。

首次安装系统缓存时更新 4 个文件，随后因旧 HAL 目录名在挂载阶段中止。修正到 `haptics-hal` 后，721 个文件全部复用，写入数为零。Fastboot 返回成功至检测到首帧为 121.91 秒。小缓存直出版为 119.73 秒，采样周期约三秒。启动耗时仍需按阶段分析。

## 历史 NativeMetal 兼容包

设备仓和相邻 NativeMetal 仓都使用 `os27`。Mesa、Rust 工具链与 iOS 18 共用，见[构建说明](BUILDING.md)。`scripts/marble_native_metal.py` 负责 arm64e 编译、链接、签名与打包。27.2 专用脚本 `scripts/build_ios27_native_metal.py` 编译显示着色器，保留 v49 手机组件与兼容墙纸，替换插件及其签名记录，移除 Turnip。

11 月 17 日内核使用 Adreno ABI v2 的任务映射版本。位掩码 8 对应任务映射，方法 19 至 21 分别用于映射、解除映射和同步。NativeMetal 通过 `task-map-abi` 使用方法 5 的 128 缓冲区提交格式。此选项随内核接口选择。此模式用于 `native-metal` 和 `daily-metal`。

`package/ios27-display` 在 backboardd 创建设备后接入 GOP 三缓冲接口。显示客户端复用仓库内的 GpuScanoutClient 和 GpuScanoutPresenter。显示着色器处理 BGRA、线性与编码半浮点画面，按面板尺寸缩放。真机验收要求 GPU 提交、呈现和显示回收计数均大于零，GPU 失败与界面进程退出计数均为零。

## 存储与启动

OrangeFox 下运行 `scripts/install_ios27.py --serial SERIAL` 检查布局，明确传入 `--write` 才会安装 OS、SystemOS 和 KernelSeed。安装过程保留 RTC 校准，按 240 GiB APFS 容器起点限制写入范围。系统清单在各段写完后更新。Data 由系统在首次启动时迁移。临时启动包使用内嵌 KernelSeed。RootStage 模式保留 CPU 0x100，Apple USB 模式把八核交给 XNU。

## 2026-12-17 真机验收

OrangeFox 写入 24B119，Data 起点为 17180897280 字节，系统末端距 Data 1651793920 字节。原有卷 UUID 保持一致，APFS 挂载完成，容量 257698037760 字节。首轮内核检查 360w-800h 墙纸目录时报错 2，兼容包在 375w-812h 资源外补充相同的 Wallpaper.plist。v49 缺少新版蓝牙运行文件，本次启动参数使用 `bluetooth=0`。

临时镜像 `68edd4d0` 真机启动通过。内核 UUID 为 `e9f023cb-ebdb-3abf-be6b-52bfc21a86b6`，七核，launchd PID 1、SpringBoard PID 30、backboardd PID 68。观察到 993 次 GPU 呈现完成，失败计数为零，界面进程退出计数为零。Wi-Fi 已有网络流量。单个应用的数据完整性和后续版本驱动适配另行验证。

## NativeMetal 真机验收

NativeMetal 分支 `os27` 使用 `0ba1335`。首版能够提交 GPU 工作，但显示客户端缺失，面板停在黑画面。接入 GPU 显示客户端后，临时启动镜像 `547580f0` 在七核、240 GiB Data 上显示主屏、搜索界面与键盘。观察到 7,873 次 GPU 提交、3,721 次呈现，GPU 失败与界面进程退出均为零。主屏背景呈黑色，运行包的 104 个墙纸文件与基线逐一相同，壁纸显示待核对。该版本沿用发布内核的显示接口，蓝牙沿用基线配置。


## 历史面板优化包

[六份镜像的完整启动参数对照](IOS27-BOOT-ARGS.md)列出 KernelSeed 中的所有参数。日常包使用 `profiles/os/ios-27.2-24B119/board.toml`，按 24B119 驱动的参数名配置固定刷新率、抢占、调度和诊断。固件在启动 XNU 前完成面板时序切换。七核 RootStage 继续提供 USB，保留 240 GiB Data。

`scripts/prepare_ios27_shaders.py` 使用共用构建目录的 `nm_air_precompile_pr74` 和挂载的 24B119 系统卷，生成 A725 专用 `os27/air-cache.nmpack`。该轮从 33 个界面库生成 388 条缓存，121 项预编译失败，由运行时按需处理。报告见 `os27/air-cache.json`。

临时包 `75e04ee0` 的固件将每帧总行数从 4832 切换到 2432。验收时 DPU 计数器实测 119.46 Hz。一次 2046 个有效帧间隔的采样中，中位数 8.35 毫秒，九十分位 11.4 毫秒。原版中位数 16.64 毫秒。界面走 GPU 缩放，DPU 直出计数为零。GPU 呈现失败和界面进程退出均为零。

从 Fastboot 返回成功计时，约 29 秒进入内核检查，124 秒内检测到呈现，134 秒通过进程和硬件时钟验收。对照包约 125 秒通过验收。启动仍需排查界面进程创建到首批 GPU 提交之间的等待。后续 `./marble os27 boot` 将首帧检测耗时记录在候选目录的 `boot-time.json`，采样周期约三秒。

### 锁屏音效与扬声器

24B119 真机锁屏音效结束后，audiomxd 把缓冲区从 1024 帧切到 4096 帧。AMCP 为 1,638,400 tick 的周期申请 1,200,000 tick 计算预算，超过 19.2 MHz 计数器对应的 960,000 tick 上限。线程策略失败使 SyncTimeline 退出，下一次系统音效报错 -66681。内核对 audiomxd 自身这类可抢占请求按本机 50 ms 上限换算，保留周期与截止时间。board_runtime 从源码编译并签入 27.2 的 MarbleHaptics.driver，插件签名见 runtime-board/report.json 的 audio_cdhash。修复后的连续锁屏播放待实机复验。
