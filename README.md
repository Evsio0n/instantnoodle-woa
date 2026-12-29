# instantnoodle-woa

[原生按键与电源交接](firmware/acpi/in2010/README.md) 包含配套 ACPI 表、表布局核验和 DXE 源码。

在一加 8（IN2010，骁龙 865）上运行 Windows 11 ARM64 的驱动、固件和程序。

[IN2010 分域温控配置](profiles/kona/README.md) 包含 op8pep 1.3.1.0、三域 EPSS 调频与构建说明。此配置已在 RAM 启动中验证，使用前需核对固件及调频控制权。

*Windows 11 ARM64 drivers, firmware and apps for the OnePlus 8 (IN2010, Snapdragon 865). No emergency calls.*

> **不支持紧急呼叫，不要依赖它求救。** 仓库里没有可以直接刷入的完整镜像，也不含高通或微软的文件。

## 现在能用什么

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/hardware-status-dark.png">
  <img alt="一加 8 在 Windows ARM64 上的硬件状态" src="docs/images/hardware-status-light.png">
</picture>

| 状态 | 功能 |
| --- | --- |
| 可用 | 显示与 GPU、视频硬件解码、扬声器与麦克风、触摸与按键、Wi-Fi、蓝牙传文件、上网、短信、通话、4K 外接显示器、自动旋转与自动亮度 |
| 部分可用 | 充电（约两分钟后停止）、USB、待机、振动（还没有接到 Windows）、相机（只在试验镜像） |
| 开发中 | 指纹 |
| 没有 | NFC、紧急呼叫 |

逐项的测试结果和限制见[硬件支持状态](docs/hardware.md)。

## 仓库结构

| 目录 | 内容 |
| --- | --- |
| [drivers](drivers/README.md) | 日用系统的驱动，按用途分类 |
| [firmware](firmware/README.md) | UEFI 组件和 ACPI 表 |
| [apps](apps/README.md) | 拨号、短信、Wi-Fi 通话 |
| [experimental](experimental/README.md) | 不在日用系统上的驱动，留作参考 |
| [tools](tools/) | 构建脚本与测试 |
| [docs](docs/README.md) | 硬件状态、EL2、Hyper-V、构建与验证记录 |

每个驱动的目录里都有说明：做什么、状态、怎么安装、怎么构建。

## 构建

需要 clang、lld-link 和 Windows 11 26100 的 WDK。

```sh
python3 tools/build.py --wdk "/path/to/Windows Kits/10"     # 编译驱动
sh tools/test.sh                                            # 在电脑上运行测试，不需要手机
```

生成的文件没有签名，要用自己的测试证书签名。安装与设置见[驱动索引](drivers/README.md#服务设置)，固件见 [firmware](firmware/README.md#构建)，程序见 [apps](apps/README.md)。

这些驱动的地址、中断和时钟都按 IN2010 写死，**在别的手机上加载可能直接死机**。

## 参与

命名规则、测试方法和不能提交的内容见 [CONTRIBUTING.md](CONTRIBUTING.md)。

## 致谢与许可

- [FlintyLemming](https://github.com/FlintyLemming)：提供 DeepSeek token。
- [gus33000](https://github.com/gus33000)：驱动方面的帮助。
- [WOA-Project](https://github.com/WOA-Project)：思路与驱动，所用驱动包见[上游与外部依赖](docs/dependencies.md)。

原创部分为 [MIT](LICENSE)。`op8venus` 为 GPL-2.0-only；`op8adsp`、`op8slpi`、`op8mdm` 和 `drivers/common` 的一部分为 APSL-2.0。以每个文件的 SPDX 行为准，全文在 [LICENSES](LICENSES/)。第三方源码与软件包遵循各自的许可。

本仓库独立于 OnePlus、Qualcomm 和 Microsoft。
