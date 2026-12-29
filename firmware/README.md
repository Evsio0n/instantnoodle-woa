# 固件部分

[IN2010 分域电源与按键交接](acpi/in2010/README.md) 提供 ACPI 表和配套 DXE 构建步骤。

一加 8 IN2010 的 UEFI 组件和 ACPI 表，基于 [Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium)。

- **状态**：开发机的启动镜像使用这些部分，但**本仓库不能生成完整的启动镜像**。平台的 DSC/FDF、OEM 的 DXE、设备树和 Windows 启动封装都不在这里。这里编出的触摸库和 PCIe 表只做过离线检查，还没有装进新的镜像在手机上试过。
- **使用**：并入现有的 IN2010 固件构建，见下文各节。
- **构建**：`./build.sh ./Mu-Silicium ./build`

| 目录 | 内容 |
| --- | --- |
| [Op8Pkg](Op8Pkg/README.md) | EL2 启动、SMMU 路由、数据机与 Wi-Fi 的 PCIe 连接、触摸交接 |
| [acpi](acpi/README.md) | 所有 ACPI 表的清单与来源 |
| [acpi/gpu](acpi/gpu/README.md)、[acpi/pep](acpi/pep/README.md)、[acpi/smmu](acpi/smmu/README.md) | GPU0、PEP 与 SMMU 的表，各有自己的生成脚本 |
| [acpi/battery](acpi/battery/README.md) | 电池与充电状态 |

## 构建

需要能编译 AArch64 Windows COFF 的 Clang、llvm-ar、Python 3 和 ACPICA 的 iasl。[UPSTREAM](UPSTREAM) 记录了所用的 Mu-Silicium 提交，与开发固件使用的相同。先把它取到另一个目录，并初始化 basecore 子模块。在本目录运行：

```sh
git clone https://github.com/Project-Silicium/Mu-Silicium.git Mu-Silicium
git -C Mu-Silicium checkout --detach e51cd877e31c8fbb322032dc4cb6715e83d25ad3
git -C Mu-Silicium submodule update --init Mu_Basecore
./build.sh ./Mu-Silicium ./build
```

产物是 `Sy771Handoff.lib`、`Touch.aml`、`Pcie0Resources.aml` 和 `Mcfg.aml`，以及编译的中间文件。库由使用它的模块链接 EDK II 的 IoLib 和 TimerLib。

要在 EDK II 里构建，把本目录加入 `PACKAGES_PATH`，再在平台 DSC 里指定库：

```ini
[LibraryClasses.AARCH64]
  Sy771HandoffLib|Op8Pkg/Library/Sy771HandoffLib/Sy771HandoffLib.inf
```

使用它的 INF 在 `[Packages]` 加上 `Op8Pkg/Op8Pkg.dec`，在 `[LibraryClasses]` 加上 `Sy771HandoffLib`，代码里包含 `<Library/Sy771HandoffLib.h>`。

## 触摸交接

在板级初始化、启动服务还可用时，调用一次 `In2010PrepareTouch (EnableTouchPower)`。供电的回调由平台实现：IN2010 上验证过的是 LDOC1（1.8 V）和 LDOA13（3.008 V），回调要负责上电顺序、稳定时间和与其他部分共用的问题。

这个库先拉住 GPIO38 复位，再调用回调；然后以开漏方式用 GPIO36/37 访问七位地址 0x48，核对控制器 ID `AC 37 71`，打开触摸感应。交给系统之前，它不再读取事件 FIFO。返回错误时，要不要发布 ACPI 表由调用者决定，断电也由平台负责。

成功后，用 `EFI_ACPI_TABLE_PROTOCOL.InstallAcpiTable` 安装一次 `Touch.aml`，前提是没有其他表描述同一个设备。Windows 驱动会得到两段引脚寄存器和 GPIO39 的输入电平。这个描述只适用于 `OPN0771` 的软件 I²C 驱动，不适用于通用的 HID-over-I²C。

## PCIe0 与 ECAM

Wi-Fi 使用 segment 0、根总线 0、下级总线 1。根端口的 DBI 窗口在 0x60000000。iATU 把下级的配置空间映射到 0x60100000，内存窗口为 0x60300000–0x63FFFFFF。资源表声明一致性访问，INTx 使用 GSIV 0xB5–0xB8。MCFG 描述两条总线的配置空间，并带有校验和。

[Op8Pkg/Library/Op8WifiLink](Op8Pkg/Library/Op8WifiLink/Pcie0Hold.c) 是开发机上这条连接的实现；[Op8ModemDxe](Op8Pkg/README.md#数据机与-wi-fi-的连接) 为 segment 2 的数据机做同样的事。

在现有的主桥初始化里安装这些表。安装前先检查有没有已存在的 PCI0 设备和 segment 0 的 MCFG；与整机的 MCFG 合并时，要保留其他 segment。平台要负责时钟与供电、设置 PHY、建立连接和 ECAM/iATU 映射，并提供可用的中断路由和隔离的一致性 DMA 转换。使用这些资源之前，先用平台正常的 PCI 栈确认根端口 17CB:010B 和设备 17CB:1101（子系统 17CB:0108）。

这些表只描述资源。实际能用的镜像里还有 PCI 归属的处理、WLAN 固件、校准数据和系统驱动的设置。

## 检查

两张 SSDT 用 iasl 20230628 编译没有错误。用上面的 Mu 头文件，Clang 生成 AArch64 COFF 目标文件，llvm-ar 生成库。`acpiexec` 得到 `\_SB.OTCH._HID` 为 OPN0771，`\_SB.PCI0._PRT` 有四条 INTx 路由。MCFG 为 60 字节，8 位校验和为 0，segment 0 覆盖总线 0–1。在自己的电脑上查看：

```sh
acpiexec -b 'evaluate _SB.OTCH._HID; evaluate _SB.PCI0._CRS; evaluate _SB.PCI0._PRT' build/Touch.aml build/Pcie0Resources.aml
```

本目录的原创部分为 [MIT](../LICENSE)。[UPSTREAM](UPSTREAM) 里的提交也是[早期 IN2010 移植](https://github.com/Evsio0n/instantnoodle-xnu/blob/7ae24f503c7ae87a873f5dcb62c4a44269bb5ef7/uefi/BASE)的基线，那个移植的目标是 XNU，不是 Windows。
