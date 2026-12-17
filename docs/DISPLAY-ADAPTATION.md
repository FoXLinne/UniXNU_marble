# 屏幕分辨率适配

调研固定到 iDroid 0.10，提交 `e8f8d3c0f891f1e9f5610ba3733294df0a3aa63c`。相关源码：[PhoneDisplay.java](https://github.com/tiann/iDroid/blob/v0.10/app/src/dev/idroid/panel/PhoneDisplay.java)、[identity.cpp](https://github.com/tiann/iDroid/blob/v0.10/kernel/identity.cpp)、[iokit.cpp](https://github.com/tiann/iDroid/blob/v0.10/kernel/iokit.cpp)。

iDroid 默认选定 390 点逻辑宽度和 3 倍渲染，按手机屏幕比例计算偶数点高度。在 marble 上实测为 390×866 点，渲染及虚拟显示原生尺寸均为 1170×2598 像素，宿主负责适配 1080×2400 面板。身份来自原始 iPhone14,7 / D27AP 设备树，artwork 子类型 2532，圆角 142/3 点，460 PPI。模式改变时刷新 MobileGestalt 缓存。

## 同机实测

| 参数 | iDroid 默认 | iDroid 指定 1080×2400@3 | 原有 native 方案 |
| --- | --- | --- | --- |
| 逻辑尺寸 | 390×866 | 360×800 | 375×812 |
| 渲染尺寸 | 1170×2598 | 1080×2400 | 1125×2436 |
| 系统原生显示尺寸 | 1170×2598 | 1080×2400 | 1080×2400 |
| scale / nativeScale | 3 / 3 | 3 / 3 | 3 / 2.88 |
| 身份 | iPhone14,7 | iPhone14,7 | 混合 N104 product-id 与 D84 身份 |
| 状态栏 provider | Split1170_Wide | Fallback | 用户报告 fallback |
| 安全区上 / 下 | 47 / 34 点 | 40 / 29 点 | 51 / 31 点，部分窗口上缘 56 点 |

iDroid 两次测量的 `_screenType` 都为 -1。默认运行的图标与状态栏采用正常 iPhone 布局，说明排查需要同时检查逻辑宽度、原生显示尺寸和设备身份。把面板像素尺寸作为 UIKit 原生尺寸的方案在本机触发 fallback。

原方案的 DPU 将 1125×2436 拉伸至 1080×2400，横向比例 0.96，纵向比例约 0.98522。新配置沿用 DPU 呈现，合成及系统原生显示尺寸设为 1170×2598，逻辑尺寸 390×866。横向缩放约 0.92308，纵向约 0.92379。1170×2598 的比例差来自偶数点高度取整，与 iDroid 默认一致。

## 当前实现

- `pack_ios27.py` 从固定摘要的 D27 设备树提取 product-id、artwork、圆角和身份属性，设置 3 倍、460 PPI 与虚拟显示尺寸。系统映像采用已安装的 24B119。
- `MarbleDisplay` 发布虚拟显示尺寸。`NativeLegacyDisplay` 用虚拟尺寸向系统提供显示模式，用物理面板尺寸限定 GOP 内存和实际输出。DPU QSEED 将渲染画面缩放至面板。
- `MarbleSetupPolicy` 在 launchd 之前备份并移走旧强制画布偏好，刷新 MobileGestalt 缓存。迁移标记为 `/private/var/db/marble-display-d27-1170x2598-v1`，后续启动保留系统生成的用户偏好。
- 运行包的设备资源使用 D27 路径，墙纸资源匹配 390w-866h。N104 保留作为 24B119 系统资源来源。

删除 `MarbleScreenGeometry` 的分类、密度、圆角、传感器区域及状态栏替换；删除 `MarblePhoneUI` 的状态栏样式、电量百分比、听写、照片、墙纸和文件保护覆盖。运行库保留显示后端所需的单画面合成和物理屏幕休眠。诊断库与诊断启动选项从源码和本次包移除。

主机检查覆盖旧画布备份、缓存迁移、迁移失败重试、重复启动，以及 DPU 几何与提交边界。包内检查核对 D27 身份、1170×2598、3 倍、460 PPI、D27 资源和运行库内容。真机结果见 `IOS27-PORT.md` 及候选目录验收文件。
