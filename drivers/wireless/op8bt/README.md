# Op8Bt：蓝牙

Op8Bt 是 QCA6390 蓝牙的 KMDF 传输驱动。它通过 UART 与芯片交换数据，并为 Windows 自带的蓝牙协议栈建立一个子设备。

- **状态**：日用系统在用。本目录编出的文件在手机上试过。
- **安装**：[Op8Bt.inf](Op8Bt.inf)，`ACPI\OPN0639`。没有注册表设置。
- **构建**：`python3 tools/build.py --wdk "/path/to/Windows Kits/10" Op8Bt`

## 固件要做的事

固件先给 QCA6390 供电，加载它的固件，并设置好 QUP0 SE6 的 UART。[Transport.asl](../../../firmware/acpi/bluetooth/Transport.asl) 提供 `ACPI\OPN0639`，用 iASL 编译后并入固件。驱动检查 UART 的地址（`0x00998000`）和长度（`0x4000`）后才映射。

## 工作方式

[op8_bt.c](src/op8_bt.c) 送出 H4 命令和 ACL 封包，事件和收到的 ACL 封包分开排队，并处理数据流里的睡眠与唤醒字节。它向 Windows 声明 SCO 旁路，UART 上不传 SCO 声音。

平时每 1 ms 轮询一次。收到睡眠标志（`0xFE`）且连续三次没有数据后，改为 20 ms，容差 10 ms。轮询中收到数据就重新计数。Windows 写入时会取消较慢的计时器，以便及时收到回复。

[handshake.c](src/handshake.c) 大约每五秒以及轮询失败时取一次快照：`Op8HciStartup` 有变化才写入设备键，`Op8BtPollV1` 最多每分钟写一次。共用的结构声明在 [handshake.h](src/handshake.h)。

## 用 Visual Studio 编译

需要 Visual Studio 2022 的 ARM64 C/C++ 工具，以及 Windows SDK 与 WDK 10.0.26100.0（KMDF 1.15）。在本目录的 Developer Command Prompt 里运行：

```cmd
msbuild Op8Bt.vcxproj /p:Configuration=Release /p:Platform=ARM64
```

产物没有签名，目录文件（.cat）要自行准备。

MIT。参考：[Microsoft Bluetooth serial HCI](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/bthxddi/)
