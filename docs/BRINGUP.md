# apple-usb-v1 构建核对

2026 年 12 月 14 日的真机基准为八核 Apple USB，设备仓 [44bec945](https://github.com/FoXLinne/UniXNU_marble/commit/44bec945) 与 NativeMetal [e907ca7](https://github.com/FoXLinne/NativeMetal/commit/e907ca7)。[清单](../profiles/apple-usb-v1.json)保留原始摘要、关键运行文件和补丁顺序。系统与 Data 来自手机 UFS。

## 从原包追溯到源码

| 核对对象 | 结果 |
| --- | --- |
| USB | 原包包含设备仓 6ee327dc 的快速拔插修复和 44bec945 的启动身份与核心配置。实现见 [MarbleUsb.cpp](../package/MarbleUsb.cpp) |
| XNU | 原包附带的 22 项与[构建清单](../patches/xnu/series)顺序、文件摘要一致。在目标 XNU 提交上按序应用通过 |
| 组件 | 构建目录中核对的 17 个组件，其对应的设备仓跟踪文件逐字节一致。组件补丁以各自的上游提交为基准，包含测试与工具差异 |
| 图形 | NativeMetal 含 f3cfc3e 的绝对路径处理及 e907ca7 的间接纹理堆初始化。旧设备仓双份 Mesa 快照中，实际编译目录对应 85fda3b3。现由独立脚本准备编译库 |
| 视频 | QcomIris 的四个 Linux 文件由 fetch-sources.py 按版本取回和核验。视频固件随运行包提供 |

2026 年 12 月 15 日用现有系统输入、XNU 工作树、SDK 和工具链重新编译、预链接及打包。内核长度为 60,882,944 字节，原包与重建包的差异为 LC_UUID 的 16 字节。启动参数、核心配置与系统来源一致。离线校验通过，运行包中 796 / 797 个文件的内容和权限一致。

NativeAdrenoMetal 主程序摘要有变化。对照构建发现 Mesa 生成的编码器头文件中操作数声明及赋值次序有差异，IR3 解析器也记录源码路径。固定 Python 哈希种子供后续构建使用。原包的真机记录适用于原始二进制，重建包待真机验证。主机 Objective-C 测试在 test_iosurface_active_ro_then_rw_shadow_fallback 触发 yShadow 断言。

## 本机复核

在设备仓执行。脚本以已保存的原包与资源为输入，核验原始摘要，独立解包候选，再比较内核和运行文件。常规启动校验始终使用各候选自己的完整摘要和 UUID。

```sh
../../tools/marble-build/venv/bin/python scripts/check_apple_usb_v1.py
../../tools/marble-build/venv/bin/python scripts/check_apple_usb_v1.py --compare ../../outputs/UniXNU_marble/ios18-port/native-metal/latest
```

[早期板级记录](https://github.com/FoXLinne/UniXNU_marble/blob/1bcdfd353009e5227afec3c2296e8c4453a05784/docs/BRINGUP.md)包含旧转译器、iOS 17 和早期实验命令。当前入口见[构建说明](BUILDING.md)。
