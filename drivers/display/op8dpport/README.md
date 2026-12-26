# op8dpport：DisplayPort 连接器

op8dpport 向高通显卡驱动 qcdx 提供 USB-C 口的 DisplayPort 连接器（端口 0）。它不操作硬件，只转达热插拔：[op8dp](../op8dp/README.md) 告诉它有没有显示器，它再告诉 qcdx。

- **状态**：日用系统在用。本目录编出的文件在手机上试过。
- **安装**：[op8dpport.inf](op8dpport.inf)，根设备 `ROOT\OP8DPPORT`，手动启动（3）。没有注册表设置。
- **构建**：`python3 tools/build.py --wdk "/path/to/Windows Kits/10" op8dpport`

它提供接收状态和请求重新同步的内核回调（[portbus.h](src/portbus.h)），op8dp 经过它们报告热插拔。设备键中的 `Op8DpSnapshotV1` 记录最近的状态。

| 文件 | 内容 |
| --- | --- |
| [op8dpport.c](src/op8dpport.c) | KMDF 设备与事件队列 |
| [op8dpnative.c](src/op8dpnative.c) | qcdx 接口的引用计数与回调 |
| [portbus.c](src/portbus.c)、[portbus.h](src/portbus.h) | 命名回调对象的句柄和引用管理 |

早期的 USB PD 驱动 op8pd 已由 op8dp 取代，见 [experimental/op8pd](../../../experimental/op8pd/)。
