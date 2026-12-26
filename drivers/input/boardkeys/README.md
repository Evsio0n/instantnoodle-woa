# boardkeys：按键服务

boardkeys 是一个 Windows 用户态服务，服务名为 `OP8BoardKeys`。它通过 WMI 读取按键状态，把音量变化送给 GPIO 按键接口。

- **状态**：日用系统在用。音量键已由 [PonWake](../ponwake/) 接手；保留这个服务，是因为它的 WMI 查询会触发 ACPI 的电源键事件。
- **安装**：自行注册为 Windows 服务，并建立只允许管理员写入的 `C:\Program Files\OP8Board`。
- **构建**：不在 `build.py` 里，单独编译，见下文。

## 工作方式

[boardkeys.c](src/boardkeys.c) 轮询 WMI，对按键去抖，再把音量变化送给 GPIO 按键接口。状态写在 `C:\Program Files\OP8Board\buttons.state`。GPIO 接口不可用时，可以另外运行 `boardkeys.exe --desktop`，由它读取这个文件并用 `SendInput` 送出按键；**它不能与 PonWake 同时使用**，否则每次按键都会算两次。松开电源键的通知由 AML 处理。

## ACPI 表

[BoardKeys.asl](../../../firmware/acpi/input/BoardKeys.asl) 提供 PNP0C0C 电源键和按键的 WMI 查询。三个来源窗口是 PMIC 仲裁器的 **observer** 窗口，对应电源键和两个音量键，地址要按目标手机上正在运行的固件确定。示例文件的启用掩码为 0，只用于离线编译。

```cmd
cd firmware\acpi\input
copy Op8KeyResources.aslinc.example Op8KeyResources.aslinc
iasl -tc BoardKeys.asl
cd ..\..\..
cl /nologo /std:c17 /W4 /O2 drivers\input\boardkeys\src\boardkeys.c /link advapi32.lib setupapi.lib user32.lib
```

实际使用时，填入验证过的 PON（PPID 0x008）、音量加（0x0c5）和音量减（0x0c6）窗口及启用掩码（位 0 电源，位 1 加，位 2 减）。上层的 SPMI 命名空间要能容纳这个 WMI 设备；已有 WMI 块时合并 `_WDG`。引脚的上拉和极性保持原样。

MIT。
