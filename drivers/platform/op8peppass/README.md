# Op8PepPass：GPU0 的过滤驱动

Op8PepPass 在 GPU0 的设备栈里加一层 KMDF 过滤设备。它没有 I/O 队列，请求由框架直接转给下一层。

- **状态**：日用系统在用。本目录编出的文件在手机上试过。
- **安装**：开机启动（0），服务名为 `IntrTrace`。没有设置，也没有日志。
- **构建**：`python3 tools/build.py --wdk "/path/to/Windows Kits/10" Op8PepPass`
