# IN2010 Windows 固件的 ACPI 表清单

UEFI 启动的开发配置包含主命名空间和多张补充表。下表标明源文件、实测模板、运行时修补和仍由平台提供的整机表。GPU0 和 PEP0/MMU0/MMU1 两张模板已与第 1389 轮镜像里的嵌入数据校验。[固件构建说明](README.md) · [构建验证](../docs/build-verification.md)

[固件内嵌表的 17 项指纹](firmware-table-hashes.json)记录了每项长度、SHA-256、段内偏移和当时的字节校验和。部分数据表要到固件发布时才填好，运行时的根表与地址需另核。

## 可在本仓库重建的部分

| 对象 | 源码或生成器 | 构建输出与集成条件 |
| --- | --- | --- |
| 触摸 SSDT，OTCH / OPN0771 | [固件版 Touch.asl](InstantnoodlePkg/Acpi/Touch.asl)；[驱动目录 Sy771.asl](../driver/input/touch/Sy771.asl) | 两份 ASL 描述同一设备，发布其中一份。固件脚本输出 Touch.aml。运行前需要完成面板供电、复位及总线所有权交接。 |
| PCIe0 根桥 SSDT，PCI0 / PNP0A08 | [Pcie0Resources.asl](InstantnoodlePkg/Acpi/Pcie0Resources.asl) | 固件脚本输出 Pcie0Resources.aml，包含根桥窗口与四项 INTx 路由。PCIe PHY、ECAM 映射、MSI 及一致性 DMA 由平台建立。 |
| MCFG | [make-mcfg.py](make-mcfg.py) | 输出 Mcfg.aml（ACPI 数据表，60 字节）。覆盖 segment 0、bus 0–1。平台已有 MCFG 时，应把这项 allocation 合入原表并保留其他根桥。 |
| 电池与适配器 SSDT，BMON、BAT0、ACAD | [BoardPower.asl](../acpi/battery/BoardPower.asl)、[生成器](../acpi/battery/generate_table.py)、[固件发布函数](../acpi/battery/BoardBattery.c) | 生成器在临时目录编译 AML 并输出 PowerTable.h。发布函数填入本机电量样本和 SPMI observer 地址、重算校验和并安装。 |
| 蓝牙传输 SSDT，BTQ0 / OPN0639 | [Transport.asl](../driver/bluetooth/Transport.asl) | 单独用 iASL 编译生成 Transport.aml。QCA6390 固件、供电、SE6 UART 状态及所有权须在交接前就绪。 |
| 按键 SSDT，OPWR、OBTN 与 SPMI WMI 查询 | [BoardKeys.asl](../driver/input/buttons/BoardKeys.asl)、[禁用示例](../driver/input/buttons/Op8KeyResources.aslinc.example) | 准备同目录 Op8KeyResources.aslinc 后编译生成 BoardKeys.aml。实际启用需要解析本机三个 observer 窗口，并检查原命名空间的 SPMI 与 WMI 资源。 |
| GPU0 的面板描述方法 | [make_panel_rom.py](../driver/graphics/make_panel_rom.py)、[方法与输入要求](../driver/graphics/panel-rom.md) | 以有权使用且与面板匹配的 XML 生成 In2010PanelRom.aslinc，在已有 GPU0 设备内部包含一次。产物是 ASL 片段；完整 GPU0、平台电源方法及 OEM XML 需另行提供。 |
| GPU0 完整 SSDT，OP8GPU3D | [GPU0 生成与求值测试](gpu/README.md) | 用户自备匹配的 Kona 参考 DSDT 与面板 XML；模板 37,678 字节，SHA-256 以 b6f1abd5 开头。发布前由固件填入板型核验后的硬件修订。 |
| PEP0 + MMU0/MMU1 联合 SSDT，OP8GMU1 | [联合表重建](pep/README.md) | 同版 Kona 参考 DSDT 和本仓板级源码可还原 20,850 字节模板，SHA-256 以 0b27eda3 开头；固件在发布前绑定 PRLG 并重新计算校验和。 |
| 双 SMMU 节点独立验证表 | [节点 ASL 和校验工具](smmu/README.md) | 两个 DeviceOp 均与联合表匹配。使用联合表的整机配置只装一次。 |

统一的 [build.sh](build.sh) 生成前三行所列的输出，另生成 Sy771Handoff.lib。其余项目按各自目录的说明构建。触觉、功放芯片识别和传感器前端都有单独边界：触觉与功放代码需要平台授予相应控制器的所有权，现有传感器前端 INF 匹配 ROOT\OP8SENS。它们也没有提供完整的 ACPI 传感器 DSP 或音频 DSP 设备树。[触觉](../driver/haptics/README.md) · [功放](../driver/audio/README.md) · [传感器 INF](../driver/sensors/op8sens.inf) · [SLPI 集成](../driver/slpi/README.md)

## 整机依赖与实验室对照

这里的“实验室记录”指开发时的反编译表、板级草案或运行结果。它们包括不同轮次和参考平台，不能拼在一起当成同一轮固件的交付表集。公开目录没有下表所列整机表的完整可重建产物。

| 整机对象 | 实验室记录能对照什么 | 复建时平台需提供什么 |
| --- | --- | --- |
| DSDT、RSDP / XSDT | 有 IN2010 开发配置的 DSDT 反编译快照和独立的 Kona MTP 参考 DSDT | 板级主命名空间、DSDT 及固件 ACPI 表管理器。由 ACPI Table Protocol 发布并检查根表发现和对象重名，尤其是 PCI0、OTCH 和 GPU0。 |
| FADT（表签名 FACP） | 有 FACP 的二进制和解码记录 | 与本次 DSDT、复位、电源能力一致的 FADT。睡眠及唤醒能力须按本机实测声明。 |
| MADT（表签名 APIC）、GTDT、PPTT | 有 APIC、GTDT 的解码记录及 PPTT 表；开发机有八个处理器的 Windows 枚举记录 | 本机 CPU UID/MPIDR、GIC 与定时器资源、处理器拓扑。PCI0 SSDT 中的 INTx 路由不足以描述系统 GIC 和 MSI。 |
| IORT | 同轮启动镜像内找到 IN2010 XBL DAL IORT 模板（4,468 字节，SHA-256 前缀 74ef2245）；这是固件内嵌模板，另有 Kona 参考对照 | 本机 requester/stream ID、SMMU 和中断翻译节点之间的关系。MCFG 只定义配置空间，不生成 IORT。接管后应分别核验 UFS、显示与 PCIe DMA。 |
| DBG2 | 有 Qualcomm USB 调试设备类型 0x8003、子类型 0x5143 的调试表记录，且有独立的启动调试实验 | 需要 KD 的配置须提供与控制器及物理链路匹配的 DBG2、OEM 数据与交接。表枚举、loader 能连和内核传输可用是三个验收点。 |

要复现整机状态，应从同一次启动记录 RSDP/XSDT 中每个表的签名、长度、OEM Table ID、revision 与校验和，再确认 Windows 实际启动的子设备。可单独编译的 SSDT、平台已安装的表、设备已启动和外设实测通过应分别记录。[整机集成说明](../docs/integration.md) · [本机功能验收](../docs/hardware.md)
