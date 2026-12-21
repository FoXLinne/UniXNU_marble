# marble 蜂窝网络和系统通话 · 24B119

这是可选的主机验证版本。保留上游 arm64e 4 KiB 配置、现有分区和默认启动参数。设备验收待维护者完成。启用后会申请蜂窝注册和数据连接，可能产生流量。请勿依赖此版本进行紧急通信。

## 实现范围

| 层次 | 实现与边界 |
| --- | --- |
| MPSS 与 IPA | 从 marble iOS 18 历史板级实现移植。ADSP 分发 MPSS IPCC，独立工作线程持有 QRTR 和 QMI 会话。IPA 使用 SM7475 的端点和 SMMU 4 KiB 映射。SMMU 页粒度独立于 XNU 页大小。 |
| SIM、信号和数据 | 依据 UIM 响应跟踪物理槽、逻辑订阅和会话代次。撤销失效的 NAS 绑定，重新发布有效线路。普通 IPv4 数据走 pdp_ip0。接口绑定的 DNS 和 Apple 连通性探测通过后，用户态服务通过 SCDynamicStore 发布低优先级路由和 DNS。服务退出或会话撤销时释放对应键。 |
| IMS 和系统电话 | 两条 IMS 连接分别使用 mux 5、6。STOP 返回 NO_EFFECT 时先读回连接状态。系统电话由 CommCenter 控制，启用时跳过离线版本的七处通话列表及刷新替代逻辑。没有诊断拨号、接听或挂断接口。 |
| 音频 | 跟踪主机与基带双方确认的通话代次。区分本地回铃、网络早期媒体和接通后的双向音频。IOAudio2 管理原生麦克风，HAL 不再重复发布 Codec。 |

来源见 [组件清单](../package/xigua/UPSTREAM.json) 和 [许可说明](../package/xigua/README.md)。SM7475 板级部分来自本地保存的 FoXLinne/UniXNU_marble iOS 18 阶段 98 源码，已适配 24B119。没有导入旧系统的存储配置。

## 从独立检出运行主机测试

在仓库根目录使用 Python 3.11 以上版本、Git 和支持 ASan、UBSan 的 Clang。以下命令将依赖放在仓库外。若已有固定版本的源码，将两个变量指向对应目录即可。

```sh
export MARBLE_QCOM_BASEBAND="$PWD/../QcomBaseband"
export MARBLE_XIGUA="$PWD/../unixnu-xigua"
git clone https://github.com/UniXNU/QcomBaseband.git "$MARBLE_QCOM_BASEBAND"
git -C "$MARBLE_QCOM_BASEBAND" switch --detach dd0199cf3300764ed52b23f4a47761f91fab21a2
git clone https://github.com/breezeczz/unixnu-xigua.git "$MARBLE_XIGUA"
git -C "$MARBLE_XIGUA" switch --detach cba129f3219ab6786309a7ac3ab7e198966a869e
sh scripts/test_hotplug.sh
python3 scripts/test_ios27_cellular.py
```

第一组使用合成 QMI 数据，覆盖空卡启动、单卡原位回插、单卡换槽、单双卡转换、双卡互换、PIN、过期回复、IMS 回收和回铃切换。第二组检查启动参数、运行包与内核配对、设备树和错误清单拒绝。两组均不连接 USB，也不需要 SIM、IPSW 或语音参数。

### 离线语音诊断

`sh scripts/test_hotplug.sh` 还会运行 `test_marble_voice_attempt.cpp`，用合成的 VOICE 消息检查呼出、接听、挂断、超时、代次变化与通话 ID 复用。测试只在内存中构造消息，无需基带或 SIM。

板级诊断代码沿用 marble iOS 18 的单次事务状态机。常规构建不定义 `MARBLE_VOICE_DIAGNOSTICS`。在主机编译检查中，可对 `MarbleModem.cpp`、`MarbleAudio.cpp` 和暂存后的 `coachz_baseband.cpp` 同时添加 `-DMARBLE_VOICE_DIAGNOSTICS=1` 核对接口。即使编入诊断代码，iOS 27 也不会注册诊断拨号和接听接口，系统电话仍由 CommCenter 控制。

## 构建可选版本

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

2. 在同一环境中构建驱动和用户态。已有 RELEASE 编译记录的工作区可重跑 `scripts/ios27_migration.py drivers`，再按上游流程链接 RELEASE 并运行 `prelink`。全新工作区的首次链接可能只有 DEVELOPMENT 记录。若出现 `___ubsan_handle_*_minimal` 或 `___zone_site_register`，先确认 RELEASE 编译记录已生成，再重建三个驱动归档并重新链接。不要将两种对象混用。
3. 用新的输出目录运行原有 `build_ios27_runtime.py` 和 `assemble_ios27_runtime.py` 命令。保留 haptics。组装步骤编译并签名 marble-cellular，合并一个 launchd 任务并重新签名，保留已存在的系统服务。无需任何旧版运行包。
4. 在原有 `pack_ios27.py` 临时启动命令中保留与设备匹配的 `--ram-boot-limit`，另加以下参数。脚本仅从禁用列表中移除 CommCenter，核对内核符号并添加 Mav23 设备树节点。恢复离线构建时取消 `MARBLE_CELLULAR`，移除这些参数并重新构建配对的内核和运行包。

```sh
--boot-arg marble-modem=1 --boot-arg marble-online=1 --boot-arg marble-ipa-stage=98
```

## 设备已有输入和写入范围

此实现假设设备已具备以下私有输入。仓库不提供安装、提取设备标识或写入分区的操作。

- iOS Data 的 `/private/var/marble/modem/` 下放置本机的 `modem.mbn`、`ipa_fws.mbn`、`modemst1.bin`、`modemst2.bin`、`fsg.bin` 和 `fsc.bin`。前三个 rmtfs 镜像各 8 MiB，fsc 为 1 MiB。写入仅保留在内存副本。可用 `scripts/prepare_marble_modem_pr.py` 从同一份 NON-HLOS 的 image/modem_pr 生成可选的 `modem_pr.pack`。
- 沿用 marble 的 Mav23 Preboot 布局。目录为 `/private/preboot/<KEY>/usr/local/standalone/firmware/Baseband/Mav23`，KEY 是 [PREBOOT_KEY](../scripts/ios27_cellular.py) 的大写十六进制。需要匹配的 Info.plist 及配套文件。仅已核验完整集的设备可复用 `stock-v1/Baseband/Mav23` 与对应的 `stock-v1/verified` 标记。
- 临时启动也会在 iOS Data 留下文件。若 Preboot 缺少对应路径，阶段 98 在上述 modem 目录创建按摘要命名的 trial 子目录，保存本次 SHNGROOT 存储清单并以只读 union 视图补齐缺失路径。该清单不是 Apple 签名票据。已有文件不覆盖。此兼容路径及固件配对需要维护者在目标安装上检查。

## 验证范围

本 PR 仅做主机验证，详见 [验证记录](../records/ios27-24B119/cellular-host.json)。主机生成的 fileset 仍需设备验收。上游维护者可分别核对冷启动、换槽后的信号与数据、双卡热插拔、呼入呼出、对端拒接后的通话界面和挂断后的音频恢复。早期 16 KiB 开发版本的实机结果不计入本分支验收。
