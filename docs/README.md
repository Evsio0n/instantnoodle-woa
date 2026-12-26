# 文档

| 文档 | 内容 |
| --- | --- |
| [hardware.md](hardware.md) | 每项功能在手机上的测试结果，以及还缺什么 |
| [el2.md](el2.md) | 固件在 EL2 运行的结果与使用范围 |
| [hyperv.md](hyperv.md) | EL2 上的 Hyper-V 与 VBS |
| [integration.md](integration.md) | 主要的板级集成点 |
| [dependencies.md](dependencies.md) | 上游项目与外部依赖 |
| [verification/build.md](verification/build.md) | 哪些文件由这里的源码编译并核对过 |
| [verification/audio.md](verification/audio.md) | 扬声器与麦克风的验收 |
| [images](images/) | 首页的状态图，源文件是 [hardware-status.html](images/hardware-status.html) |

## 开发机的配置

- Windows 11 ARM64 从内置 UFS 启动，八个 CPU 核心都在使用。
- 固件从高通的 QHEE 接管 EL2，Windows 以 Hyper-V 为根分区运行，VBS 已启用，音频与传感器 DSP 也在 EL2 下工作。
- 电源管理由自写的 [op8pep](../drivers/power/op8pep/README.md) 负责，取代高通的 qcpep；CPU 调频与温度保护由 [op8gov](../drivers/power/op8gov/README.md) 执行。SoC 还不能进入深度睡眠。
- 显卡和 Wi-Fi 使用高通的驱动，部分文件有[修改](../drivers/display/qcdx/port.md)。

只有仓库里的源码还不能组装出同样的系统：还需要完整的固件整合、手机自己的固件文件和厂商的 Windows 驱动。
