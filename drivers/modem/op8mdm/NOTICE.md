# 来源与许可

以每个文件的 SPDX 行为准。

| 文件 | 来源 | 许可 |
| --- | --- | --- |
| `src/core/mhi_host.c`、`src/core/mhi_host.h`、`tests/test_mhi.c` | [dekefake/hackios-op8pro](https://github.com/dekefake/hackios-op8pro) 提交 `e5631cd` 的 MHI 主机，经 [instantnoodle-xnu](https://github.com/Evsio0n/instantnoodle-xnu) 移植。改动写在文件开头 | [APSL-2.0](../../../LICENSES/APSL-2.0.txt) |
| `src/core/fat.c`、`src/core/sahara.c`、`src/core/qrtr.c`、`src/core/tftp.c`、`src/core/sat.c`、`src/core/sim.c`、`src/core/data.c`、`src/core/dcm.c`、`src/core/diag.c`、`src/core/run.c`，`src/core/mdm.h` 和上述各文件的同名头文件，`src/` 里的 `*_internal.h` | 移植自同两个项目的蜂窝部分（`tools/nf/cell`），改写成与系统无关的模块 | [APSL-2.0](../../../LICENSES/APSL-2.0.txt) |
| 其余文件 | 为本项目编写 | [MIT](../../../LICENSE) |

- `src/windows/` 的 MbbCx 与 NetAdapterCx 用法参考 Microsoft 的示例 `network/wwan/cxwmbclass`。
- `src/core/phy.inc` 是手机设备树里的 PCIe PHY 寄存器表。
- 协议对照了 Linux 的 `drivers/bus/mhi`、`net/qrtr`、tqftpserv 和 Android 的公开源码。
- 仓库不含任何高通固件，也不含由固件生成的清单。
