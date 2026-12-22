# 安装器

适用于启用 UniXNU AppSync 的 marble。主屏幕打开“安装器”，从“文件”选择 IPA，核对应用名称、版本、大小和包标识，点“安装到本机”并确认。也可在“文件”里长按 IPA，选择“分享”并用“安装器”打开。

安装器在本机读取归档中的 Payload/*.app/Info.plist，通过 LSApplicationWorkspace 提交临时副本。用户确认前，安装器不会向系统提交安装请求。相同包标识会请求更新现有应用。安装权限与系统服务由目标设备提供。

在工作区的设备仓执行 `python3 apps/Installer/build.py`。构建使用 Xcode 的 iPhoneOS SDK、Clang、Swift 和本地临时签名。脚本校验签名、测试 IPA 解析和无效文件处理，输出到工作区的 `outputs/UniXNU_marble/Installer/Installer.ipa`。

安装调用参考 UniXNU 的 `scripts/appsync/appinst.m`。许可见 [LICENSE](LICENSE)。
