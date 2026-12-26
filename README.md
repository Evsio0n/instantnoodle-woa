# instantnoodle-woa

Windows 11 ARM64 board support for the OnePlus 8 **IN2010** (instantnoodle, Snapdragon 865). The board firmware can also take EL2 away from Qualcomm's QHEE hypervisor, after which Windows runs with Hyper-V and VBS enabled; since 2026-12-11 the audio and sensor DSPs also run at EL2 and this EL2 configuration is the development phone's daily system. All of the board's own drivers that run on that system are in [driver](drivers/README.md); they include hardware decoding of H.264, HEVC and VP9, and since 2026-12-24 the modem (mobile data, SMS, VoLTE and Wi-Fi calls; **no emergency calls**) and 4K external displays over USB-C. This source snapshot contains independently buildable UEFI components, board drivers, and hardware validation tools. See [hardware status](docs/hardware.md) for the development phone's results and [build verification](docs/verification/build.md) for what was reproduced from these sources.

一加 8 IN2010 的 Windows on ARM 板级移植。开发机已进入八核 Windows 桌面，从内置 UFS 启动，Adreno 650 完成 D3D11.1 像素回读，Wi-Fi 可上网，蓝牙可传文件。固件可从 QHEE 接管 EL2，此后 Windows 以 Hyper-V 为根分区、VBS 处于运行状态；2026-12-11 起音频与传感器 DSP 也在 EL2 下运行，这一配置已成为开发机的日用系统。亮度滑杆经 GPU0 `BLCP` 修正为单调。自写的 PEP（op8pep）自 2026-12-15 起在日用系统中完全取代高通 qcpep：管理 GPU0 与双 SMMU，在 GPU0 准备阶段自行打开 GMU 时钟，接管 Windows 的 CPU 性能状态（调频仍由 op8gov 执行），并读取 AOSS 睡眠统计。Windows 物理双扬声器和主麦克风均已通过端点测试；触摸、振动、电量及原生自动旋转也有真机记录。仓库提供可独立构建的源码组件；组装同款整机还需要完整固件集成、设备固件和厂商 Windows 驱动。

日用系统上运行的自写驱动都在 [driver](drivers/README.md)，拨号、短信与 Wi-Fi 通话的程序在 [apps](apps/README.md)。Edge 和 Windows 媒体播放器用自写的 Venus 驱动硬件解码 H.264、HEVC 与 VP9。2026-12-24 起，日用系统可以用蜂窝网络上网、收发短信、打电话（VoLTE 与 Wi-Fi 通话），也可以经 USB-C 接 4K 显示器。**不支持紧急呼叫，不要依赖它求救。**

## 硬件状态

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/hardware-status-dark.png">
  <img alt="OnePlus 8 Windows ARM64 各层硬件状态，2026-12-26" src="docs/images/hardware-status-light.png">
</picture>

[查看各功能的真机验证范围与待办](docs/hardware.md) · 图的源文件：[docs/images/hardware-status.html](docs/images/hardware-status.html)

## 源码导航

| 目录 | 内容 | 构建或使用入口 |
| --- | --- | --- |
| [firmware](firmware/) | 固定 Mu-Silicium 基线、SY771 交接库、GPU0、PEP/双 SMMU、触摸、PCI0 和 MCFG | [固件组件构建](firmware/README.md) · [ACPI 表清单](firmware/acpi/README.md) |
| [firmware/Op8Pkg](firmware/Op8Pkg/) | 板级 EL2 包：SEC 阶段 EL2 进入、EL2 DXE 驱动、数据机与 Wi-Fi 的 PCIe 连接、固定 DRAM 记录表与 RAM 测试开关（开关全部预设关闭） | [整合与建置](firmware/Op8Pkg/README.md) |
| [firmware/acpi/battery](firmware/acpi/battery/) | 电量计读取、PMIC 输入状态、供 Windows CmBatt 使用的电池 SSDT | [生成并集成电池表](firmware/acpi/battery/README.md) |
| [drivers](drivers/README.md) | **日用系统的全部自写驱动**：清单、统一的构建脚本、服务设置 | [驱动索引](drivers/README.md) |
| [drivers/video](drivers/video/) | Venus 硬件解码（H.264、HEVC、VP9）：内核驱动与 D3D11 层 | [安装与结果](drivers/video/README.md) |
| [drivers/display/qcdx](drivers/display/qcdx/) | Qualcomm 图形驱动的移植记录、修改清单与生成脚本，D3D11 绘制回读 | [实测版本与修改](drivers/display/qcdx/port.md) · [渲染测试](drivers/display/qcdx/README.md) |
| [drivers/audio/op8adsp](drivers/audio/op8adsp/)、[op8audio](drivers/audio/op8audio/) | 音频 DSP 后端（含通话的声音）与 Windows 播放、录音端点 | [后端](drivers/audio/op8adsp/README.md) · [端点](drivers/audio/op8audio/README.md) · [录放验收](docs/verification/audio.md) |
| [drivers/sensors/op8slpi](drivers/sensors/op8slpi/)、[op8sens](drivers/sensors/op8sens/) | 传感器 DSP 与 Windows 传感器 | [DSP](drivers/sensors/op8slpi/README.md) · [前端](drivers/sensors/op8sens/README.md) |
| [drivers/platform/op8qrtr](drivers/platform/op8qrtr/)、[op8pil](drivers/platform/op8pil/) | 两个 DSP 的服务目录与启动顺序；GPU 与视频固件的加载 | [op8qrtr](drivers/platform/op8qrtr/README.md) · [op8pil](drivers/platform/op8pil/README.md) |
| [drivers/power/op8gov](drivers/power/op8gov/) | CPU 调频与温度保护 | [op8gov](drivers/power/op8gov/README.md) |
| [drivers/input](drivers/input/)、[op8bt](drivers/wireless/op8bt/)、[op8dpp](drivers/wireless/op8dpp/) | 触摸、电源键、音量键；蓝牙传输；本机的 Wi-Fi MAC | [输入](drivers/input/README.md) · [蓝牙](drivers/wireless/op8bt/README.md) · [MAC](drivers/wireless/op8dpp/README.md) |
| [drivers/modem/op8mdm](drivers/modem/op8mdm/)、[apps](apps/) | SDX55 数据机：上网、双卡、短信、通话、定位；拨号、短信与 Wi-Fi 通话程序 | [op8mdm](drivers/modem/op8mdm/README.md) · [程序](apps/README.md) |
| [drivers/platform/op8usb](drivers/platform/op8usb/)、[op8dp](drivers/display/op8dp/)、[op8dpport](drivers/display/op8dpport/)、[op8charge](drivers/power/op8charge/) | USB 主机、外接显示器、充电监测 | [USB](drivers/platform/op8usb/README.md) · [外接显示器](drivers/display/op8dp/README.md) · [USB-C 连接器](drivers/display/op8dpport/README.md) · [充电](drivers/power/op8charge/README.md) |
| [experimental/op8haptic](experimental/op8haptic/)、[op8amp](experimental/op8amp/)、[op8audiodma](experimental/op8audiodma/) | 振动、功放诊断、音频 DMA 方案（都不在日用路径上） | [振动](experimental/op8haptic/README.md) · [功放](experimental/op8amp/README.md) · [DMA](experimental/op8audiodma/README.md) |
| [drivers/power/op8pep](drivers/power/op8pep/) | 自写 PEP，装在 qcpep 的位置上：GPU0 与双 SMMU、qcdx 私有接口、GMU 时钟、Windows CPU 性能状态。不完整：没有深度睡眠，显示只管 DP 时钟，不管 PCIe | [有什么、缺什么](drivers/power/op8pep/README.md) |
| [docs/el2.md](docs/el2.md) | EL2 固件运行与 EL2 下 DSP 的真机结果、使用范围 | [实测结果](docs/el2.md) |
| [docs/hyperv.md](docs/hyperv.md) | EL2 上 Hyper-V 与 VBS 的实测结果与限制 | [实测结果](docs/hyperv.md) |

## 从哪里开始

- **只想构建驱动**：准备 clang、lld-link 和 26100 的 WDK，运行 `python3 tools/build.py --wdk <路径>`，见[驱动索引](drivers/README.md#构建)。部分目录另有 VS 2022 的 `.vcxproj`。普通 D3D11 验证程序只需要 SDK。
- **从固件开始**：按 [firmware/README.md](firmware/README.md) 检出上游固定提交，再编译 AArch64 库及 ACPI 表。电池表要在启动时填入本机数据后发布。完整开发机镜像中的板级 DSC/FDF 集成、RAM 启动封装和若干厂商模块需另行取得或实现。
- **复现硬件结果**：先选择[硬件表](docs/hardware.md)中的单个功能。提交反馈时给出机型、固件和驱动版本、端点或芯片状态、实际操作结果；分享日志前请移除设备序列号、网络标识和个人文件路径。

[上游项目与外部依赖](docs/dependencies.md) · [集成与验证要点](docs/integration.md) · [EL2 接管](docs/el2.md) · [Hyper-V 与 VBS](docs/hyperv.md) · [本次源码构建记录](docs/verification/build.md) · [MIT 许可证](LICENSE)

## 致谢

- [FlintyLemming](https://github.com/FlintyLemming)：提供 DeepSeek token。
- [gus33000](https://github.com/gus33000)：驱动方面的帮助。
- [WOA-Project](https://github.com/WOA-Project)：思路与驱动（所用驱动包见[上游项目与外部依赖](docs/dependencies.md)）。

Thanks to FlintyLemming for the DeepSeek token, to gus33000 for help with the drivers, and to WOA-Project for the ideas and the drivers.

本仓库独立于 OnePlus、Qualcomm 和 Microsoft。MIT 适用于贡献者有权授权的原创部分；第三方源码与软件包遵循各自的许可。例外：`drivers/video/op8venus` 是 GPL-2.0-only，`op8adsp`、`op8slpi`、`op8mdm` 与 `drivers/common` 的一部分是 APSL-2.0，以每个文件的 SPDX 行为准。
