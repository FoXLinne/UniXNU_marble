# 在其他设备上复用 marble 修改

## 单个组件

[manifest.json](components/manifest.json) 记录每个组件的 Git 地址、基准提交、设备仓路径和补丁 SHA-256。以下示例在新目录中应用显示补丁，适合从设备仓根目录执行。

```sh
patch="$PWD/patches/components/GopFramebuffer.patch"
dest=$(mktemp -d)
git -C "$dest" init -q
git -C "$dest" fetch --depth=1 https://github.com/UniXNU/GopFramebuffer.git e47c1b8de169cd2bd0b885c7d85e433010e3cdf2
git -C "$dest" checkout --detach FETCH_HEAD
git -C "$dest" apply --check "$patch" && git -C "$dest" apply --index "$patch"
git -C "$dest" diff --cached --stat
```

每份补丁覆盖对应仓库的源码、测试和选定的构建输入，保留上游独有文件。差异包括版本演进。移植前按设备核对寄存器、内存布局、面板、电源、固件和系统 ABI。上游许可证随组件保留。

| 补丁 | 相关实现与依赖 |
| --- | --- |
| [Adreno740](components/Adreno740.patch) | GPU 队列、内存、抢占与提交。结合板级 MarbleAdreno、MarbleGmu 和 AdrenoPM4 |
| [AdrenoMetal](components/AdrenoMetal.patch) | 内核加速器基类 ABI 和主机显示测试使用的两个头文件。运行插件由 NativeMetal 仓构建 |
| [GopFramebuffer](components/GopFramebuffer.patch) | 显示提交、围栏与休眠，配合 MarbleScanout 和面板代码 |
| [ShengUfs](components/ShengUfs.patch) | 请求完成、传输与根卷访问。板级实现见 MarbleUfs、MarbleRootDisk 和 MarbleSystemOS |
| [Ath12kWifi](components/Ath12kWifi.patch) | WCN6855 驱动兼容层、源码清单与测试。配合 MarbleWifi 和设备固件 |
| [QcaBluetooth](components/QcaBluetooth.patch) | 传输、会话及用户态服务，配合板级串口和蓝牙固件 |
| [ArmCpu](components/ArmCpu.patch)、[ArmDTPlatform](components/ArmDTPlatform.patch) | CPU 与设备树平台接口 |
| [DarwinBoot](components/DarwinBoot.patch) | EFI 交接与驻留服务，配合 MarblePkg |
| [QcomGeniSpi](components/QcomGeniSpi.patch) | SPI 地址映射，配合触摸驱动 |
| [RamBlock](components/RamBlock.patch)、[SoftwareAES](components/SoftwareAES.patch) | 稀疏卷与系统 ABI |
| [XnuPrelink](components/XnuPrelink.patch) | 内核集合布局、匹配与检查 |

AdrenoFirmware、AdrenoPM4、AppleKeyStoreState、ArmSmmu4K 在本次选定的文件范围内与清单基准一致。QcomIris 的 Linux 依赖由[独立清单](../ios18/sources/QcomIris/tools/source-lock.json)固定。Mesa 使用[单独的构建入口](../scripts/build_marble_mesa.py)。

## XNU

在干净的 Apple XNU `43a90889846e00bfb5cf1d255cdc0a701a1e05a4` 检出上执行。下例在设备仓根目录运行，`XNU` 指向该检出。路径相对清单所在目录，顺序与内核构建共用。

```sh
set -e
test "$(git -C "${XNU:?set XNU}" rev-parse HEAD)" = 43a90889846e00bfb5cf1d255cdc0a701a1e05a4
while IFS= read -r file; do
    git -C "$XNU" apply --index "$PWD/patches/xnu/$file"
done < patches/xnu/series
```

## 维护

修改组件后暂存对应源码与来源记录。运行 `python3 scripts/export_component_patches.py --write` 从 Git 暂存区生成补丁。脚本在临时目录获取各上游提交，应用补丁并比较 Git 文件树。运行 `python3 scripts/export_component_patches.py` 联网复核，`python3 scripts/test_marble_sources.py` 离线检查暂存区文件摘要、清单与补丁。提交时一并暂存 `patches/components/`。

旧补丁见[历史目录](https://github.com/FoXLinne/UniXNU_marble/tree/1bcdfd353009e5227afec3c2296e8c4453a05784/upstream_patches)。旧版 AdrenoMetal 的完整实现见[历史源码](https://github.com/FoXLinne/UniXNU_marble/tree/1bcdfd353009e5227afec3c2296e8c4453a05784/ios18/sources/AdrenoMetal)。
