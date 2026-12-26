# 主要板级集成点

## 启动与内部存储

开发机通过临时加载的 UEFI 启动 Windows Boot Manager，再从内部 UFS 上的 Windows 卷启动。这里提供板级接口与单项验证材料。要复建完整启动链，还需与 IN2010 固件内存图、UFS 路由、板级配置和操作系统启动文件配套。编译独立 SSDT 并不生成可启动的手机镜像。ACPI 表应以本机实际枚举资源发布；SW/原生 I²C 共用管脚时须明确单一所有者。

## QCA6390 Wi-Fi

Windows 的可用记录来自 PCIe0 的 17CB:1101、子系统 17CB:0108。固件先完成端点上电、链路和 ECAM 描述。开发配置将 qcwlan 的 DMA 地址宽度限制为 32，并选用设备对应的原机 BDF；还需确保设备端对发送描述符的缓存一致性与 ACPI 描述一致。开发记录中，设备已显示 Started 且能关联 AP 时，多段发送描述符仍出现丢帧。应先验证固件下载、BDF 选择与发送完成，再验证 DHCP 和实际双向数据传输。公开 PCI 表仅覆盖资源声明；详见 [edk2](../firmware/README.md) 和 [厂商驱动来源](dependencies.md)。

## 图形与显示

实测组合使用改过的 Qualcomm KMD。板级资源、电源、GPU 固件加载、DSI/MDSS 管线和 UBWC 的改动见[图形移植记录](../drivers/display/qcdx/port.md)。

内置屏幕点亮、硬件渲染、视频解码分别验收。开发机通过一套配对的 UEFI/ACPI、平台驱动、KMD 与 UMD 完成 D3D11 渲染。发布树包含可重新编译的像素检查程序；厂商图形二进制和实验性修订由各自来源管理。SDR 亮度可控制；HDR 仍需核对活动显示路径、颜色描述、面板亮度与色彩测试。

## SLPI 传感器

SM8250 的 SLPI 与音频 ADSP 是不同的 DSP 域。在已测开发配置中，Windows 加载本机传感器固件并取得 READY。[op8slpi](../drivers/sensors/op8slpi/) 经 GLINK 完成 SensorsPD FastRPC attach，发送和回复的上下文一致、返回值为零。QRTR 服务 400 与本机 registry 配置让系统可订阅实际传感器。原始光照数据、HID 枚举、自动旋转与自动亮度分层核验。发布的 [运动数据层](../drivers/sensors/op8slpi/) 和 [Windows VHF 前端](../drivers/sensors/op8sens/) 都有独立使用或构建入口。传感器 registry 与固件镜像由构建者从自己的手机取得。

## 板载播放与录音

板载播放经 Windows PortCls 的 WaveRT render 端点、音频 ADSP 的 ASM/ADM/AFE 和 tertiary MI2S（端口 0x1004）到两颗 TFA9874。SE15 I²C 负责功放控制。端点交给后端的 PCM 为 48 kHz/16 位/双声道；MI2S 配置为 24 位有效数据装入两个 32 位时隙。主麦克风使用 DMIC2、TX macro、WCD938x 的 mic bias 与独立 AFE 采集路径；应用看到 48 kHz/16 位/单声道 capture 端点。两个端点和各自的通过证据列于[音频验证记录](verification/audio.md)。

[端点](../drivers/audio/op8audio/)与[音频后端](../drivers/audio/op8adsp/)需使用配套的共享协议。准备固件时以目标 Windows 内存图核验音频 DSP 的保留区，区分 SLPI 与 ADSP 两个域。音频 DMA 使用平台所拥有的音频 stream 映射，明确端点与后端的缓冲所有权，停止后再交回内存。独立的[功放检查工具](../experimental/op8amp/)与正式音频后端互斥。

## 两个 DSP 的启动

日用系统由 [op8qrtr](../drivers/platform/op8qrtr/) 依序加载 op8slpi 与 op8adsp，并为两者维护同一份 QRTR 服务目录。固件在 EL2 时，子系统通过 TrustZone 验证后由各自的驱动放出重置；它们的 SMMU 路由由固件建立，驱动只检查。

## 视频解码

Venus 只能有一个主人。使用自写驱动时，GPU0 的 ACPI 描述不能再包含视频引擎，op8pil 要设 `VenusNative=1`；在 EL2 下，固件还要为视频固件建立 SMMU 路由（`QHEE_EL2_VENUS_FW`）。步骤见 [drivers/video](../drivers/video/README.md#安装)。
