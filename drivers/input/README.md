# 触摸与按键

[op8kgpio](op8kgpio/README.md) 与 OPN0B10 和 ACPI0011 配套。

| 目录 | 内容 | 状态 |
| --- | --- | --- |
| [sy771](sy771/) | 触摸屏驱动 | 日用 |
| [ponwake](ponwake/) | 电源键唤醒屏幕、音量键 | 日用 |
| [boardkeys](boardkeys/) | Windows 服务，触发 ACPI 的电源键事件 | 日用 |

对应的 ACPI 表在 [firmware/acpi/input](../../firmware/acpi/input/)。PonWake 所用的 `ACPI\OPN0B09` 表不在本仓库。
