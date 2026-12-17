# USB-C：PD 与 DisplayPort

| 文件 | 内容 |
| --- | --- |
| `op8pd.c` | PM8150B 上的 USB PD：协商、DP Alt Mode。常驻模式见 `keeper.inc` |
| `acpi.inc` | 把热插拔状态交给 GPU0 的 ACPI 方法（Mode 10） |
| `native-source.inc` | 把状态交给 op8dpport（Mode 13） |
| `fsa.inc` | FSA4480 开关：把 SBU 接到 DP AUX |
| `op8dpport.c`、`op8dpnative.c` | 向显示驱动提供 USB-C 连接器接口的 KMDF 驱动 |
| `portbus.h` | 两支驱动之间的回调通道 |

只有手机作为供电方、对面是转接器时才会启动 PD。手机作为受电方时不做任何事，维持 5 V。

## 现状

- 与 USB-C 转 HDMI 转接器可以协商 5 V / 900 mA，并进入 DP Alt Mode，显示驱动也收到了热插拔。
- 外屏还没有画面：DPCD AUX 没有回应。
- 日用系统的 USB 启动脚本在 EL2 下会提前停止，所以 op8pd 目前没有运行，见 [usb](../usb/)。
- `op8pd.c` 可以编译，但手机上的文件是较早的版本，没有做逐字节比对。op8dpport 与手机相同。
