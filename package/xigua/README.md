# 蜂窝与语音组件来源

[UPSTREAM.json](UPSTREAM.json) 列出 [breezeczz/unixnu-xigua](https://github.com/breezeczz/unixnu-xigua/tree/cba129f3219ab6786309a7ac3ab7e198966a869e) 的文件路径和 SHA-256。许可见 [LICENSE](LICENSE)。[UniXNU/QcomBaseband](https://github.com/UniXNU/QcomBaseband/tree/dd0199cf3300764ed52b23f4a47761f91fab21a2) 源自 HoshinoYumeka 的 Trogdor-ipadOS，许可见 [LICENSE.coachz](LICENSE.coachz)。MarbleBsp18.h 沿用其 BSP 与 vendor reporting 实现。

[构建脚本](../../scripts/marble_xigua.py) 校验外部目录中的源文件，在构建输出内生成 xigua 和 marble-xigua 两份工作副本。补丁只应用到副本。SM7475 使用自己的 IPA 端点、SMMU、时钟与语音校准。IMS 停止请求返回 NO_EFFECT 时，板级逻辑需要再次查询连接状态，然后才能释放该会话。

[构建与验证说明](../../docs/CELLULAR.md) 列出固定版本、环境变量、设备输入和验证范围。
