# 电池与充电状态

板级固件用 GPIO48/49 读取 BQ27541，并通过 PM8150B 的 SPMI observer 读取 USBIN 与 SMB5 状态。SSDT 提供 ACPI0003 和 PNP0C0A，Windows 使用自带的 CmBatt。

- **状态**：已在开发机上验证电量显示与拔插通知。实际快充功率、充放电曲线和热控制需另行验证。
- **安装**：并入固件的 DXE 模块，见[构建和接入](#构建和接入)。
- **构建**：`python3 generate_table.py`

## 构建和接入

安装 Python 3 和 ACPICA 的 `iasl`，执行 `python3 generate_table.py`。脚本检查 SSDT 长度、校验和和十个运行时占位符，输出当前目录的 `PowerTable.h`。

在板级 AARCH64 DXE 模块的 INF 中加入 `BoardBattery.c`、`BatteryGauge.c`、`ChargerSources.c`，添加 MdePkg，并包含本目录。在固件确认机型、GPIO 与电量计访问权后，通过 `PublishBoardPower(BootServices, &sample)` 取样并安装表。ACPI Table Protocol 必须已就绪。一次启动只调用一次。本组件假定没有独立的 Windows SE16 驱动同时占用电量计管脚。

`BoardPower.asl` 是模板。必须经发布函数以经过验证的本机采样和 observer 地址替换占位符后使用。端口过程中要保留读失败、超时、芯片识别和 GPIO 还原逻辑。`ChargerSources.c` 将研发固件共用的 SPMI 代码整理为该组件专用的读取实现。
