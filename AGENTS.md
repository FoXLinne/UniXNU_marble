# marble 维护规则

开发入口与操作见 [README.md](README.md)。在工作区根目录运行 `./marble` 查看开发版，运行 `./marble build` 生成镜像。设备变动进入本仓，驱动变动进入配套 NativeMetal 仓。主线使用带范围的英文 Conventional Commits 单行提交。

设备操作按用户指定范围执行。RootStage2 握手成功后使用 `reboot-bootloader`。临时启动使用 `fastboot boot`。持久刷写、切换系统与重建 Data 各需明确指令。设备身份、密钥、磁盘、日志及产物留在本机。

系统版本与内核 ABI 使用各自的配置。功能说明集中于 README，开发记录沿 Git 主线维护。新增能力前查阅组件目录与现有实现。
