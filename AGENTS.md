# marble 维护规则

- 运行 `./marble`。从 `current` 续接，`latest` 表示最近打包，`last-boot` 表示最近发送的临时镜像。每份镜像使用同目录的 `kernel.macho` 读日志。操作见 [工作区](docs/WORKSPACE.md)。
- [功能进度](docs/IOS18-PORT.md) 是交接页。功能结论、明确故障或下一步变化时，覆盖对应行。日常试包、摘要、计数和路径交给工具。历史记录按问题查阅。
- 按用户给出的目标推进到验收。调试时选一个能区分原因的现象，复现一次，读相关日志，改动后复测。仅要求开机时，以 SpringBoard 和 backboardd 运行为止。截图、线程栈和长时间采样各按故障选用。
- 新增能力前查 UniXNU 的 `components.toml` 与现有实现。按 [构建说明](docs/BUILDING.md) 选输入，运行相关检查。板级工作提交到本仓，NativeMetal 提交到相邻插件仓。按功能拆分，使用英文 `type(scope): subject` 单行提交。
- 默认用 Fastboot 临时启动。刷写分区、重建 Data、切换系统和上游同步各按用户明确任务执行。系统镜像、密钥、备份、缓存和设备日志留在本地。
