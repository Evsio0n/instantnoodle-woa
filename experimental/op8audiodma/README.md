# op8audiodma：由 Windows 管理音频 DMA

op8audiodma 为 ACPI 里的音频 DMA 设备提供一个接口，让音频 DSP 的驱动（[客户端代码](src/audio_dma.h)）能向 Windows 取得这个设备的 DMA 适配器。它没有 I/O 队列、用户设备名和 IOCTL，也不访问 MMIO 或 SMMU。

- **状态**：试验性质，没有上机。日用的 [op8adsp](../../drivers/audio/op8adsp/) 不用它，而是使用固件为流 0x1801 建立的路由和自己的非缓存缓冲区。用过这个接口的版本在 git 历史的 `16380a1`。
- **安装**：[Op8AudioDma.inf](Op8AudioDma.inf)，`ACPI\OPN0D01`，只允许 SYSTEM 访问。固件没有明确启用时，这个设备不会出现。
- **构建**：用 Visual Studio 编译，见下文。

## 固件的条件

[示例 SSDT](acpi/AudioRequester.asl) 使用 `\_SB.ARQ0` 和硬件 ID `OPN0D01`，默认状态是“不存在”。平台只有在**全部**满足下列条件时，才能提供 `\_SB.ADQF()`：

- 这个 ACPI 路径上的设备就是真正的音频 DMA 设备。Windows HAL 能通过 IORT 找到正确的 IOMMU 和硬件流（预期为 SID 0x1801），并放进独立的音频 DMA 域。固件还要提供正确的地址上限和一致性属性。同一个硬件流有多个身份时，要明确只由一方拥有。
- 使用期间，这个设备的 DMA 转换由 Windows 拥有，音频引擎使用 HAL 适配器给出的逻辑地址。它与现有的 DSP、音频端口驱动和固件驱动已经约定好资源归谁。只取得适配器，不能证明硬件路由是对的。
- DSP 进行 DMA 时，设备保持供电和固定。强制切换 D 状态、S0 低功耗、Sx、重启或更换 DMA 域之前，要先停止播放和录音。设备被意外移除或固件复位时，平台要先停掉 DMA，映射才能消失。目前没有从提供方通知客户端中止的机制。如果平台可能在没有事先通知的情况下失去或重新分配这个域，应把音频引擎和 DMA 放在同一个 PnP 设备下，并使用受电源管理的队列和 `EvtDeviceD0Exit`。

开发板当时把音频设备放在另一个命名空间里，它的 IORT 项不适用于这个示例。不要因为机型相同就用 ROOT 设备代替，或直接启用 `ADQF`；必须先有整个平台验证过的 IORT 和供电约定。

## 使用者与生命周期

[客户端](src/audio_dma.h)要求恰好有一个启用的接口，GUID 为 `{c46acff2-484e-4b5c-b90e-411d7ff81305}`。它用 `IoGetDeviceObjectPointer` 以 `FILE_READ_DATA` 打开设备，取得底层 PDO 的引用，调用 `IoGetDmaAdapter`，再用这个适配器分配缓冲区。文件对象一直保留到流停止、两块缓冲区释放、适配器释放之后。无法确认已停止时，这些资源要保留到平台恢复。

提供方要求 ACPI 枚举、由内核打开、只有一个使用者、只读且不带子路径。打开成功后，它持有 KMDF 的 D0 引用，并暂时阻止正常的停止和移除。打开失败时两者都撤回；平时在**文件关闭**时释放，即客户端最后一个文件引用消失之后，而不是句柄清理时。断电或移除后不再接受新的使用者。文件开着时，系统睡眠和意外移除仍可能发生，要在平台层面处理，见上文。参考：[KMDF 停止与移除](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/wdfdevice/nf-wdfdevice-wdfdevicesetstaticstopremove)、[取得 DMA 适配器](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/wdm/nf-wdm-iogetdmaadapter)

## 用 Visual Studio 编译

需要 ARM64 工具和 Windows SDK/WDK：

```cmd
msbuild Op8AudioDma.vcxproj /p:Configuration=Release /p:Platform=ARM64
iasl -tc acpi\AudioRequester.asl
```

离线检查使用 WDK 10.0.26100.0 和 KMDF 1.15，得到没有签名的 ARM64 原生驱动，只导入 `ntoskrnl.exe` 和 `WDFLDR.SYS`。ACPICA 20230628 编译示例没有警告；`acpiexec` 在没有平台方法时得到 `_STA` 为 0，提供一个合成的方法时为 0x0F。这只证明固件的开关有效。

在合格的平台上还要检查：资源是否正确；内核能独占打开，用户程序和第二个使用者会被拒绝；使用中和关闭后的移除与重新分配；播放和录音只用 HAL 给的逻辑地址；先停止声音再释放映射；启动或关闭中途被打断时的行为。目前没有做过真实的 PDO 占用、Driver Verifier、硬件 DMA 或 Sx 恢复测试。

## 离线核对 IORT

```sh
python3 acpi/verify_board_iort.py /path/to/captured-IORT.bin
python3 -B acpi/test_board_iort.py -v
```

输入要是从**正在运行的 Windows** 取得的完整表，包括 ACPI 表头。脚本显示表的 SHA-256 和找到的节点位置，检查长度、校验和、节点和映射的范围、设备的完整 ACPI 名称（包括补齐写法）、到 SID 0x1801 的唯一直接映射，以及 0x15000000 处的 Arm MMU-500 或通用 SMMUv2。第二个设备也直接映射到这个流时，报告冲突；其他有效的节点不受影响。返回 1 表示检查没有通过或文件无法读取。

开发机的桌面系统当时有 17 张 ACPI 表，没有 IORT，所以没有任何表能满足这里的条件。即使结构相符，仍要确认表来自正在运行的系统、有对应的 PDO、DMA 已隔离、供电与生命周期合格，并真的经过 HAL 传输。测试数据只在内存里使用，不会安装。

[开发板的实测路由和离线候选表](acpi/board-binding.md)
