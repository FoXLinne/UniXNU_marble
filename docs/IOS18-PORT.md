# marble · iOS 18.7.11 · 22H384

执行 `./marble` 查看实际版本。采用七核 XNU、RootStage USB、120 Hz 和双环抢占。

用户确认 `hwdec-v16-rootstage` 可开机，报告调暗、调亮时闪屏，休眠后点按反复闪烁、唤醒困难。原包带旧 EFI 与蓝牙连接代码，视频固件依赖 Data。新构建同步面板高速亮度命令、USB 恢复与蓝牙会话管理，随包加入 `vpu20_4v.mbn`，移除触觉诊断任务。

下表按功能保留真机结论。开机验收覆盖系统界面进程，各功能沿用注明的测试范围。

| 功能 | 已观察到的结果 | 下次验证 |
| --- | --- | --- |
| 启动与存储 | UFS 启动，64 GiB Data，RootStage 可读内核日志。Apple USB 曾配对并运行 SSH | 两种 USB 模式分别验证拔插和锁屏重连 |
| NativeMetal 与 GLES | 桌面、Safari、设置可渲染，动态条纹和游戏字体修复。v13 强制 SYSMEM 后出现闪烁和发热，v14 恢复 GMEM、程序复用及 IOSurface 围栏等待 | Arcaea 实际游玩核对丢字、Sky 音符和闪烁，复测 PiliPlus 画面 |
| 视频 | v7 真机播放 H.264、HEVC 8 位 1080p60 和 HEVC 10 位 4K30，PiliPlus 729 帧零丢帧 | VP9 实际解码和连续切换视频 |
| 音频与触觉 | perf-v2 两轮熄屏恢复后游戏有声。内核自检可振动 | 主动锁屏后播放、系统触觉入口 |
| 显示与电源 | 标准和放大视图硬件缩放、自动锁屏、休眠恢复、CPU 与 GPU 调频已有运行记录 | 观察自动调暗、点按回亮、深睡后触摸和实体键唤醒。电池统计、环境光与原彩待验证或接入 |
| 网络与蓝牙 | Wi-Fi 关联、DHCP、睡眠恢复收包。鼠标可配对和重连，AirPods 出盒掉线 | 蓝牙音频、键盘及多设备连接 |
| 界面 | 标准缩放恢复多处布局，手动锁屏可触发 SpringBoard | 键盘右缘裁切、照片墙纸添加、横屏显示 |

NativeMetal 主机测试中， `test_iosurface_active_ro_then_rw_shadow_fallback` 在 `05b23e9` 与 `3ecd503` 均触发 `yShadow` 断言。PM4 单测通过，额外解码比对需要 `cffdump`。
