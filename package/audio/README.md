# marble AudioReach 与 AW88263

板级入口为 `../MarbleAudio.cpp`。本目录保存 GPR、AudioReach 协议与功放配置输入。

| 文件 | 用途 |
| --- | --- |
| `ShengGpr.c`、`ShengGpr.h` | GPR 包头、编码、解码与服务查询 |
| `ShengAudioReach.c`、`ShengAudioReach.h` | APM graph 生命周期、缓冲映射和 TDM 配置 |
| `MarbleSpeakerAbi.h` | `/dev/marble-speaker` 的版本化 PCM 包约束 |
| `MarbleAmplifierProfile.inc` | AW88263 原机 Music profile 寄存器配置 |

功放与线路输入来自 marble DTS、AW88263 驱动和原机 ACF。摘要与寄存器来源见 `../../profiles/audio/aw88263-music.json`；本地参考输入位于工作区 `outputs/UniXNU_marble/audio-20261110/reference/`，来源目录由同级 `references.json` 记录。

物理功放 I2C 地址为 0x34、0x35，芯片 ID 为 0x2032。DSP 端点采用 TDM 96 kHz、双声道、PCM32；系统 HAL 48 kHz 输入经板级插件转换。具体时钟、slot 和引脚配置随当前源码保留。

主机 graph 检查入口为 `../../scripts/tests/marble_audio_graph.c`，系统播放结果见 [音频阶段记录](../../records/audio-2026-11-11/README.md)。扬声器锁屏恢复与系统触觉保持待修复状态。

## iOS 27.2 24B119 原生输入与通话

- 系统输入使用 `../MarbleCodecDevice.cpp` 发布 HPMic，底部 ADC1 单声道 48 kHz S16。IOAudio2Family 负责用户客户端和授权。HAL 不能同时发布占位 Codec。选中输入且开始读帧后才启动采集，失去授权、挂断或停止后清空缓存。
- `MarbleAudioInput.inc` 和 `MarbleInputDma.h` 处理四槽 10 ms DMA 和有界队列。`MarbleMemoFilter.h` 为录音路径加入 95 Hz 二阶高通，仅处理用户启动的麦克风流。用 `scripts/test_marble_memo_filter.cpp` 检查频响、重置和满幅输入。不要把滤波器套到听筒、扬声器或通话图。
- `../MarbleSystemCall.inc` 只跟踪系统发起的通话操作。两端报告同一线路接通后才允许 `MarbleVoiceMedia.inc` 和 `MarbleVoiceDuplex.inc` 切换听筒和双麦。检查接通、释放、静音、时钟和普通播放恢复。声音是否清楚须由双方确认。
- `marble-modem=1` 时，`../RootWatchdogPolicy.c` 必须留出系统电话服务，`../ios27-runtime/MarbleUiPolicy27.c` 必须保留系统原生通话列表与刷新行为。音频相关的三处 19.2 MHz 时钟校正独立于此开关。
