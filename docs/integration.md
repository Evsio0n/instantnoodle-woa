# 主要板级集成点

## 启动与内部存储

开发机通过临时加载的 UEFI 启动 Windows Boot Manager，再从内部 UFS 上的 Windows 卷启动。这里提供板级接口与单项验证材料。要复建完整启动链，还需与 IN2010 固件内存图、UFS 路由、板级配置和操作系统启动文件配套。编译独立 SSDT 并不生成可启动的手机镜像。ACPI 表应以本机实际枚举资源发布；SW/原生 I²C 共用管脚时须明确单一所有者。

## QCA6390 Wi-Fi

Windows 的可用记录来自 PCIe0 的 17CB:1101、子系统 17CB:0108。固件先完成端点上电、链路和 ECAM 描述。开发配置将 qcwlan 的 DMA 地址宽度限制为 32，并选用设备对应的原机 BDF；还需确保设备端对发送描述符的缓存一致性与 ACPI 描述一致。开发记录中，设备已显示 Started 且能关联 AP 时，多段发送描述符仍出现丢帧。应先验证固件下载、BDF 选择与发送完成，再验证 DHCP 和实际双向数据传输。公开 PCI 表仅覆盖资源声明；详见 [edk2](../edk2/README.md) 和 [厂商驱动来源](dependencies.md)。

## 图形与显示

实测组合使用改过的 Qualcomm KMD。板级资源、电源、GPU 固件加载、DSI/MDSS 管线和 UBWC 的改动见[图形移植记录](../driver/graphics/port.md)。

内置屏幕点亮、硬件渲染、视频解码分别验收。开发机通过一套配对的 UEFI/ACPI、平台驱动、KMD 与 UMD 完成 D3D11 渲染。发布树包含可重新编译的像素检查程序；厂商图形二进制和实验性修订由各自来源管理。SDR 亮度可控制；HDR 仍需核对活动显示路径、颜色描述、面板亮度与色彩测试。

## SLPI 传感器

SM8250 的 SLPI 与音频 ADSP 是不同的 DSP 域。在已测开发配置中，Windows 加载本机传感器固件并取得 READY。经 GLINK 完成 SensorsPD FastRPC attach，发送和回复的上下文一致、返回值为零。QRTR 服务 400 与本机 registry 配置让系统可订阅实际传感器。原始光照数据、HID 枚举、自动旋转与自动亮度分层核验。发布的 [运动数据层](../driver/slpi/) 和 [Windows VHF 前端](../driver/sensors/) 都有独立使用或构建入口。注册表配置、固件镜像和完整 Windows DSP 启动服务属于整机集成依赖。

## 扬声器

板级控制是 SE15 的两颗 TFA9874（0x34、0x35）；音频样本来自音频 ADSP 的 APR、ASM/ADM/AFE，经 TERT_MI2S_RX 端口 0x1004。板级配置是双声道 48 kHz、两个 32 位时隙。应在读回两颗功放 revision、确认静音流完成与时钟稳定后，再用机型匹配的 profile 和保护策略做低电平分声道测试。当前 [音频组件](../driver/audio/) 提供控制端识别源码，进度表尚未将播放标为通过。
