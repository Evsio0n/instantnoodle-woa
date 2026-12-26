# PonWake：电源键唤醒与音量键

PonWake 在按下电源键时点亮屏幕，并把两个音量键报告给 Windows。

- **状态**：日用系统在用。本目录编出的代码与日用文件相同，只有编进去的源码行号不同。
- **安装**：[PonWake.inf](PonWake.inf)，`ACPI\OPN0B09`：PM8150 的 PON 通道 `0x0c6d0000` 和中断 513。对应的 SSDT 不在本仓库。没有注册表设置。
- **构建**：`python3 tools/build.py --wdk "/path/to/Windows Kits/10" PonWake`

## 电源键

[ponwake.c](src/ponwake.c) 在 PASSIVE_LEVEL 处理松开按键。同一次按键约 50 ms 后还会以 ACPI 按键事件到达 Windows，而那个事件会关掉已经亮着的屏幕。所以驱动在松开后等 250 ms：如果屏幕仍然是暗的，并且之前已经暗了超过一秒，才报告用户活动并请求点亮屏幕。

## 音量键

音量键接在 PM8150 的 GPIO 6 和 7，与电源键共用 SPMI 仲裁器的同一个中断，因此 Windows 自带的按键驱动用不上。[volbus.c](src/volbus.c) 读取引脚，[volhid.c](src/volhid.c) 用虚拟 HID 报告音量加和音量减。按住不放时，由 Windows 重复。

不要同时运行 [boardkeys](../boardkeys/) 的 `--desktop` 进程，否则每次按键都会算两次。

## 记录与测试

设备键有 `PonWakePhase`、`PonWakeStatus` 和 `PonWakeIrqFlags`。服务的 `Parameters` 键有松开、点亮和唤醒的次数，以及 `SxWakeStatus`。设置 Sx 唤醒失败不影响设备加载。

读取引脚的部分可以在电脑上测试：

```sh
sh tools/test.sh ponwake
```

MIT。参考：[Microsoft VHF](https://learn.microsoft.com/en-us/windows-hardware/drivers/hid/virtual-hid-framework--vhf-)
