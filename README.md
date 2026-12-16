# instantnoodle-woa

Windows 11 ARM64 board support for the OnePlus 8 **IN2010** (instantnoodle, Snapdragon 865). The board firmware can also take EL2 away from Qualcomm's QHEE hypervisor, after which Windows runs with Hyper-V and VBS enabled; since 2026-12-11 the audio and sensor DSPs also run at EL2 and this EL2 configuration is the development phone's daily system. This source snapshot contains independently buildable UEFI components, board drivers, and hardware validation tools. See [hardware status](docs/hardware.md) for the development phone's results and [build verification](docs/build-verification.md) for what was reproduced from these sources.

一加 8 IN2010 的 Windows on ARM 板级移植。开发机已进入八核 Windows 桌面，从内置 UFS 启动，Adreno 650 完成 D3D11.1 像素回读，Wi-Fi 可上网，蓝牙可传文件。固件可从 QHEE 接管 EL2，此后 Windows 以 Hyper-V 为根分区、VBS 处于运行状态；2026-12-11 起音频与传感器 DSP 也在 EL2 下运行，这一配置已成为开发机的日用系统。亮度滑杆经 GPU0 `BLCP` 修正为单调。自写的 PEP（op8pep）自 2026-12-15 起在日用系统中完全取代高通 qcpep：管理 GPU0 与双 SMMU，在 GPU0 准备阶段自行打开 GMU 时钟，接管 Windows 的 CPU 性能状态（调频仍由 op8gov 执行），并读取 AOSS 睡眠统计。Windows 物理双扬声器和主麦克风均已通过端点测试；触摸、振动、电量及原生自动旋转也有真机记录。仓库提供可独立构建的源码组件；组装同款整机还需要完整固件集成、传感器 DSP 加载后端、设备固件和厂商 Windows 驱动。

## 硬件状态

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/hardware-status-dark.png">
  <img alt="OnePlus 8 Windows ARM64 各层硬件状态，2026-12-11" src="docs/images/hardware-status-light.png">
</picture>

[查看各功能的真机验证范围与待办](docs/hardware.md) · 图的源文件：[docs/hardware-status.html](docs/hardware-status.html)

## 源码导航

| 目录 | 内容 | 构建或使用入口 |
| --- | --- | --- |
| [edk2](edk2/) | 固定 Mu-Silicium 基线、SY771 交接库、GPU0、PEP/双 SMMU、触摸、PCI0 和 MCFG | [固件组件构建](edk2/README.md) · [ACPI 表清单](edk2/acpi-inventory.md) |
| [edk2/Op8Pkg](edk2/Op8Pkg/) | 板级 EL2 包：SEC 阶段 EL2 进入、EL2 DXE 驱动、固定 DRAM 记录表与 RAM 测试开关（全部预设关闭） | [整合与建置](edk2/Op8Pkg/README.md) |
| [acpi/battery](acpi/battery/) | 电量计读取、PMIC 输入状态、供 Windows CmBatt 使用的电池 SSDT | [生成并集成电池表](acpi/battery/README.md) |
| [driver/input](driver/input/) | SY771 KMDF/VHF 触摸、音量和电源按键相关程序与 ACPI 描述 | [输入构建说明](driver/input/README.md) |
| [driver/bluetooth](driver/bluetooth/) | QCA6390 H4/UART 传输与 Windows 蓝牙栈接入 | [Op8Bt 构建与所需固件交接](driver/bluetooth/README.md) |
| [driver/haptics](driver/haptics/) | SE11 GENI I²C 与 AW8697 波形装载、读回和单次播放 | [振动驱动](driver/haptics/README.md) |
| [driver/sensors](driver/sensors/) | 将样本发布为 Windows VHF HID 传感器的 KMDF 前端 | [回调契约与前端构建](driver/sensors/README.md) |
| [driver/slpi](driver/slpi/) | 开发版实际使用的 SEE 运动订阅和事件解码、可在电脑上运行的协议检查 | [SLPI 依赖与用例](driver/slpi/README.md) |
| [driver/windows-audio](driver/windows-audio/) | op8audio 的 Windows WaveRT 播放与录音端点 | [端点构建](driver/windows-audio/README.md) |
| [driver/adsp](driver/adsp/) | 音频 DSP 后端、APR 播放与采集、双向缓冲交接 | [后端与平台依赖](driver/adsp/README.md) |
| [driver/audio-dma](driver/audio-dma/) | 将板级音频 DMA 请求者接到 Windows DMA 适配器的 KMDF 接口 | [固件绑定与电源条件](driver/audio-dma/README.md) |
| [driver/audio](driver/audio/) | SE15 双 TFA9874 控制与静音时钟检查 | [功放诊断](driver/audio/README.md) · [真机录放验收](docs/audio-verification.md) |
| [driver/graphics](driver/graphics/) | Qualcomm KMD 移植记录、原包校验、MDSS 显示补丁和 D3D11 绘制回读 | [实测版本与显示补丁](driver/graphics/port.md) · [渲染测试](driver/graphics/README.md) |
| [driver/op8pep](driver/op8pep/) | 自写 PEP（日用 1.2.15.0，取代 qcpep）：GPU0/双 SMMU 管理、qcdx 私有接口、GMU 时钟、Windows CPU 性能状态、温度上限回报、AOSS 睡眠统计；可逐字节重建日用二进制 | [构建与真机记录](driver/op8pep/README.md) |
| [docs/el2.md](docs/el2.md) | EL2 固件运行与 EL2 下 DSP 的真机结果、使用范围 | [实测结果](docs/el2.md) |
| [docs/hyperv.md](docs/hyperv.md) | EL2 上 Hyper-V 与 VBS 的实测结果与限制 | [实测结果](docs/hyperv.md) |

## 从哪里开始

- **只想构建驱动**：安装 VS 2022 的 ARM64 工具及匹配的 Windows 11 SDK/WDK。进入相应驱动目录，按其 README 用 `Release|ARM64` 构建。普通 D3D11 验证程序只需要 SDK。
- **从固件开始**：按 [edk2/README.md](edk2/README.md) 检出上游固定提交，再编译 AArch64 库及 ACPI 表。电池表要在启动时填入本机数据后发布。完整开发机镜像中的板级 DSC/FDF 集成、RAM 启动封装和若干厂商模块需另行取得或实现。
- **复现硬件结果**：先选择[硬件表](docs/hardware.md)中的单个功能。提交反馈时给出机型、固件和驱动版本、端点或芯片状态、实际操作结果；分享日志前请移除设备序列号、网络标识和个人文件路径。

[上游项目与外部依赖](docs/dependencies.md) · [集成与验证要点](docs/integration.md) · [EL2 接管](docs/el2.md) · [Hyper-V 与 VBS](docs/hyperv.md) · [本次源码构建记录](docs/build-verification.md) · [MIT 许可证](LICENSE)

## 致谢

- [FlintyLemming](https://github.com/FlintyLemming)：提供 DeepSeek token。
- [gus33000](https://github.com/gus33000)：驱动方面的帮助。
- [WOA-Project](https://github.com/WOA-Project)：思路与驱动（所用驱动包见[上游项目与外部依赖](docs/dependencies.md)）。

Thanks to FlintyLemming for the DeepSeek token, to gus33000 for help with the drivers, and to WOA-Project for the ideas and the drivers.

本仓库独立于 OnePlus、Qualcomm 和 Microsoft。MIT 适用于贡献者有权授权的原创部分；第三方源码与软件包遵循各自的许可。
