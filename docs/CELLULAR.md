# marble 蜂窝网络和系统通话 · 24B119

蜂窝网络为 24B119 可选构建。启用后系统会申请蜂窝注册和数据连接，可能产生流量。紧急通信请使用其他设备。

## 实现范围

| 层次 | 实现与边界 |
| --- | --- |
| MPSS 与 IPA | 从 marble iOS 18 历史板级实现移植。ADSP 分发 MPSS IPCC，独立工作线程持有 QRTR 和 QMI 会话。IPA 使用 SM7475 的端点和 SMMU 4 KiB 映射。SMMU 页粒度独立于 XNU 页大小。 |
| SIM、信号和数据 | 依据 UIM 响应跟踪物理槽、逻辑订阅和会话代次。撤销失效的 NAS 绑定，重新发布有效线路。普通 IPv4 数据走 pdp_ip0。接口绑定的 DNS 和 Apple 连通性探测通过后，用户态服务通过 SCDynamicStore 发布低优先级路由和 DNS。服务退出或会话撤销时释放对应键。 |
| IMS 和系统电话 | 两条 IMS 连接分别使用 mux 5、6。STOP 返回 NO_EFFECT 时先读回连接状态。系统电话由 CommCenter 控制，启用时跳过离线版本的七处通话列表及刷新替代逻辑。没有诊断拨号、接听或挂断接口。 |
| 音频 | 跟踪主机与基带双方确认的通话代次。区分本地回铃、网络早期媒体和接通后的双向音频。IOAudio2 管理原生麦克风，HAL 不再重复发布 Codec。 |

来源见 [组件清单](../package/xigua/UPSTREAM.json) 和 [许可说明](../package/xigua/README.md)。SM7475 板级部分来自本地保存的 FoXLinne/UniXNU_marble iOS 18 阶段 98 源码，已适配 24B119。没有导入旧系统的存储配置。

## 构建可选版本

依赖 QcomBaseband 的 dd0199cf3300764ed52b23f4a47761f91fab21a2 和 unixnu-xigua 的 cba129f3219ab6786309a7ac3ab7e198966a869e。默认位置分别为工作区 work/upstream 下的 QcomBaseband-marble 和 unixnu-xigua。自定义路径可设置 MARBLE_QCOM_BASEBAND 和 MARBLE_XIGUA。

1. 沿用上游 24B119 工作区与 Xcode 工具链。保留原有固件摘要检查。另需本机 vendor EROFS 镜像、`dump.erofs` 和 [AudioReach graphservices](https://github.com/AudioReach/audioreach-graphservices/tree/49cabef6adee2939530591220537d563519866dc)。`VENDOR_IMAGE` 指向镜像，`GRAPHSERVICES` 指向该提交的源码目录。使用空的输出目录，提取工具拒绝覆盖已有包。

```sh
export MARBLE_VOICE_DIR="$PWD/../marble-voice-24B119"
mkdir -p "$MARBLE_VOICE_DIR"
for route in single dual rve
do
    python3 scripts/prepare_marble_voice.py "$VENDOR_IMAGE" "$GRAPHSERVICES" \
        "$MARBLE_VOICE_DIR/$route.pack" --route "$route" || exit 1
done
export MARBLE_CELLULAR=1
```

2. 在设备仓根目录运行 `./marble os27 --slot board-metal build`。构建器生成配套的内核、运行包、启动参数与 Mav23 设备树。输入齐全的设备可用 `./marble os27 --slot board-metal boot` 临时启动。

## 设备已有输入和写入范围

此实现假设设备已具备以下私有输入。仓库不提供安装、提取设备标识或写入分区的操作。

- iOS Data 的 `/private/var/marble/modem/` 下放置本机的 `modem.mbn`、`ipa_fws.mbn`、`modemst1.bin`、`modemst2.bin`、`fsg.bin` 和 `fsc.bin`。前三个 rmtfs 镜像各 8 MiB，fsc 为 1 MiB。写入仅保留在内存副本。可用 `scripts/prepare_marble_modem_pr.py` 从同一份 NON-HLOS 的 image/modem_pr 生成可选的 `modem_pr.pack`。
- 沿用 marble 的 Mav23 Preboot 布局。目录为 `/private/preboot/<KEY>/usr/local/standalone/firmware/Baseband/Mav23`，KEY 是 [PREBOOT_KEY](../scripts/ios27_cellular.py) 的大写十六进制。需要匹配的 Info.plist 及配套文件。仅已核验完整集的设备可复用 `stock-v1/Baseband/Mav23` 与对应的 `stock-v1/verified` 标记。
- 临时启动也会在 iOS Data 留下文件。若 Preboot 缺少对应路径，阶段 98 在上述 modem 目录创建按摘要命名的 trial 子目录，保存本次 SHNGROOT 存储清单并以只读 union 视图补齐缺失路径。该清单不是 Apple 签名票据。已有文件不覆盖。此兼容路径及固件配对需要维护者在目标安装上检查。
