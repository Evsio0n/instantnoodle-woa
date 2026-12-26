# Sy771：触摸屏

Sy771 是触摸控制器 SY771 的 KMDF 驱动，经 Windows 自带的 VHF 报告触摸，最多十点，坐标为竖屏 1080 × 2400。

- **状态**：日用系统在用。本目录编出的文件在手机上试过。
- **安装**：[Sy771.inf](Sy771.inf)，`ACPI\OPN0771`。Windows 自带的绑定不可用时，再用 [Op8Vhf.inf](Op8Vhf.inf) 绑定 VHF 子设备。没有注册表设置。
- **构建**：`python3 tools/build.py --wdk "/path/to/Windows Kits/10" Sy771`

## 固件要做的事

固件先初始化控制器，并把 GPIO36/37 完全交给驱动，见[触摸交接](../../../firmware/README.md#触摸交接)。[Sy771.asl](../../../firmware/acpi/input/Sy771.asl) 描述这两个引脚和低电平有效的事件线 GPIO39，用 iASL 编译后并入固件。

## 工作方式

[sy771.c](src/sy771.c) 检查三项内存资源和控制器 ID。在 D0 状态，单次计时器在每轮结束 8 ms 后开始下一轮。事件线为低时读取事件，另外每 32 轮也读一次。[report.c](src/report.c) 的描述符与 [report.h](src/report.h) 的数据帧一一对应。离开 D0 时停止轮询，尽量送出松手报告，再释放总线。

## 用 Visual Studio 编译

需要 Visual Studio 2022 的 ARM64 工具、Windows SDK/WDK、KMDF 1.15 和 VhfKm.lib：

```cmd
msbuild Sy771.vcxproj /p:Configuration=Release /p:Platform=ARM64
```

MIT。参考：[Microsoft VHF](https://learn.microsoft.com/en-us/windows-hardware/drivers/hid/virtual-hid-framework--vhf-)
