# 上游与外部依赖

| 来源 | 用途 | 集成边界 |
| --- | --- | --- |
| [Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) / [Project Mu](https://github.com/microsoft/mu) | UEFI 基础、EDK II 接口与工具 | 确切基线见 [firmware/UPSTREAM](../firmware/UPSTREAM)，按各仓库的许可使用 |
| [WOA-Project Kona Windows drivers](https://github.com/WOA-Project/windows_silicon_qcom_kona) | Qualcomm 的图形、SMMU、PEP、音频、SSC 和其他 Windows 候选包 | 仓库中可找到驱动和 INF；核对硬件 ID、版本、板型和配套配置 |
| [Qualcomm Reference Drivers · SC8180](https://github.com/WOA-Project/Qualcomm-Reference-Drivers/tree/ad6e472836d40d6ba81855e57bbd3c7c0522735f/8180_CLS/200.0.117.0) | QCA6390 PCIe Windows 驱动对照 | 开发机使用 SC8180 CLS 家族和本机校准；Kona 软件枚举包有不同绑定 |
| [OnePlusOSS SM8250](https://github.com/OnePlusOSS/android_kernel_oneplus_sm8250) | 原厂设备树、GPIO、PMIC、音频、马达等 Linux 参考 | 核对具体机型、原始分支及上游许可证 |
| [instantnoodle-xnu](https://github.com/Evsio0n/instantnoodle-xnu) | 同机协议、传感器、音频与蜂窝实现 | 移植代码为 APSL-2.0，来源见 [adsp](../drivers/audio/op8adsp/NOTICE.md)、[slpi](../drivers/sensors/op8slpi/NOTICE.md)、[qrtr](../drivers/common/NOTICE.md)、[modem](../drivers/modem/op8mdm/NOTICE.md) |
| [dekefake/hackios-op8pro](https://github.com/dekefake/hackios-op8pro) | 同一颗数据机的 MHI 主机与蜂窝流程 | APSL-2.0，经 instantnoodle-xnu 移植，见 [modem](../drivers/modem/op8mdm/NOTICE.md) |
| [woadialer](https://github.com/WOA-Project/woadialer)、[Chat](https://github.com/WOA-Project/Chat) | 拨号与短信程序的界面 | MIT，见 [apps](../apps/README.md#来源) |
| [Linux venus 驱动](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/tree/drivers/media/platform/qcom/venus) | Venus 的缓冲计算与 HFI 封包格式 | `drivers/video/op8venus` 因此为 [GPL-2.0-only](../drivers/video/op8venus/NOTICE.md) |
| [Windows Driver Kit](https://learn.microsoft.com/en-us/windows-hardware/drivers/download-the-wdk) | ARM64 驱动、VHF 与 SDK | 构建者自行安装相配的 WDK、SDK、编译器；签名由构建者管理 |

芯片固件、无线 BDF、传感器 registry、功放 profile 和马达波形通常来自机型匹配的原厂软件。它们保留各自权利状态，由构建者从获准使用的来源取得。本项目 MIT 授权范围为原创代码和文档。根目录下的硬件状态描述涵盖开发机整套环境；源码、外部依赖和验收范围在各目录单独列出。
