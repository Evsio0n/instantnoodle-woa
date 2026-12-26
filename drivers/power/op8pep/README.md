# op8pep：平台电源扩展插件（PEP）

op8pep 是 IN2010 的 Windows Power Engine Plug-in。它装在高通 PEP 驱动 qcpep 的位置上，是系统里唯一的 PEP。

- **状态**：日用系统在用，**功能不完整**，见[有什么，缺什么](#有什么缺什么)。本目录编出的文件还没有在手机上运行过，见[与手机上版本的关系](#与手机上版本的关系)。
- **安装**：[op8pep.inf](op8pep.inf)，`ACPI\QCOM2519`，开机启动（0），要同时装上 op8gov。步骤见[安装与回退](#安装与回退)。
- **构建**：`WDK=/path/to/Windows\ Kits/10 sh drivers/power/op8pep/build.sh`，见[构建](#构建)。

**它是一支不完整的 PEP。** 它只管理 GPU、两个 SMMU 和 CPU 的性能请求。多数电源域和时钟由固件在开机时打开，之后一直开着；op8pep 不会在设备闲置时关掉它们，SoC 也还不能进入深度睡眠。它的作用是让 Windows 不依赖 qcpep 就能开机、使用 GPU、按 Windows 的要求调整 CPU 频率。

## 有什么，缺什么

| 功能 | 状态 |
| --- | --- |
| 向 PoFx 注册，接管 `\_SB.GPU0`（12 个组件）、`\_SB.MMU0`、`\_SB.MMU1` | 有。F 状态和 D 状态的变化会记录并回报完成，但不开关任何电源域或时钟 |
| GPU 启动时的 GMU 时钟 | 有。固件没开时由 op8pep 打开（200 MHz） |
| 给 GMU 的带宽命令（GPU→DDR、GPU→CFG） | 有。只有这块板子的档位 |
| GPU 的 ACD（电压骤降保护） | 有。经 AOP 的 QMP 邮箱开关 |
| CPU 性能状态（Windows PPM） | 有。op8pep 回答 Windows，频率寄存器由 [op8gov](../op8gov/) 写 |
| 把温度上限告诉 Windows | 有。上限由 op8gov 决定 |
| AOSS 睡眠计数 | 只读，用来查看待机时有没有真的睡着 |
| 外接显示器（DisplayPort）的链路与像素时钟 | 有。qcdx 要求切换时由 op8pep 设置（`DpClocks`，默认打开） |
| 显示组件的其他时钟与带宽请求 | 只检查和记录，不执行 |
| GPU 的低温电压限制（LTVR） | 只有接口，还没有数据来源，所以查询一律回报失败 |
| CPU 闲置状态（LPI） | 没有。由 Windows 按 ACPI 的 `_LPI` 处理 |
| RSC 与 SoC 深度睡眠（S0ix） | 没有。实测待机 8 分钟，三个睡眠计数都是 0 |
| 显示旋转器的两个时钟 | 有。固件没开时由 op8pep 打开 |
| 电压投票（RPMh） | 部分。能把 MMCX（显示与视频）保持在 128 级（显示 300 MHz 需要的级别），默认关闭（`RpmhVote`，日用系统设为 1），还没有随显示或视频的需要升降；CX、MX 没有 |
| 显示（MDSS）、PCIe、USB 的电源管理 | 没有 |

## 源码

| 文件 | 内容 |
| --- | --- |
| [`src/driver.c`](src/driver.c) | 驱动入口与 PnP，启动顺序写在文件开头 |
| [`src/pep_main.c`](src/pep_main.c) | 向 PoFx 注册 |
| [`src/dstate.c`](src/dstate.c) | 设备电源管理（DPM）通知的分派 |
| [`src/owner.c`](src/owner.c) | 已接管的设备：句柄、引用计数、各组件的闲置状态 |
| [`src/idle_work.c`](src/idle_work.c) | F 状态变化，经 PoFx 的工作线程完成 |
| [`src/cpu/perf.c`](src/cpu/perf.c) | 组件性能状态的注册、请求与查询 |
| [`src/display/display_request.c`](src/display/display_request.c)、[`src/display/display_schema.c`](src/display/display_schema.c) | 显示组件的请求记录与对照表 |
| [`src/cpu/cpu_ppm.c`](src/cpu/cpu_ppm.c) | CPU 性能状态 |
| [`src/gpu/gmu_prepare.c`](src/gpu/gmu_prepare.c)、[`src/display/rot_prepare.c`](src/display/rot_prepare.c) | GPU 启动前要打开的时钟：GMU、显示旋转器 |
| [`src/display/dp_clock.c`](src/display/dp_clock.c) | 外接显示器的链路与像素时钟 |
| [`src/rpmh/rpmh_votes.c`](src/rpmh/rpmh_votes.c) | MMCX 的电压投票 |
| [`src/rpmh/cmd_db.c`](src/rpmh/cmd_db.c)、[`src/rpmh/rsc.c`](src/rpmh/rsc.c)、[`src/rpmh/vote.c`](src/rpmh/vote.c) | RPMh 底层：查资源地址、发送命令、合并各用户的投票 |
| [`tests/`](tests/) | 在电脑上运行的测试：RPMh 底层、旋转器时钟、DP 时钟 |
| [`src/gpu/bcm.c`](src/gpu/bcm.c) | GPU 带宽命令 |
| [`src/gpu/qcdx_private.c`](src/gpu/qcdx_private.c)、[`src/ext_source.c`](src/ext_source.c) | 显卡驱动 qcdx 使用的私有接口：ACD、LTVR、显示时钟请求 |
| [`src/resource_interface.c`](src/resource_interface.c)、[`src/acpi/smmu_resources.c`](src/acpi/smmu_resources.c) | qcsmmu 使用的资源接口 |
| [`src/links.c`](src/links.c) | 设备接口的启用与停用 |
| [`src/acpi/object.c`](src/acpi/object.c)、[`src/acpi/device_data.c`](src/acpi/device_data.c)、[`src/acpi/gpu_states.c`](src/acpi/gpu_states.c) | 执行 ACPI 方法，读取 `PEP0.STND` 并与已知的板级定义比对 |
| [`src/watchdog_client.c`](src/watchdog_client.c) | 测试固件开着看门狗时一起喂狗；自己从不开启 |
| [`src/feature.c`](src/feature.c) | 注册表设置，`Status_*` 记录 |
| [`src/report/monitor.c`](src/report/monitor.c)、[`src/report/sleep_stats.c`](src/report/sleep_stats.c)、[`src/report/thermal.c`](src/report/thermal.c)、[`src/report/gcc_report.c`](src/report/gcc_report.c)、[`src/utilities.c`](src/utilities.c) | 只做诊断：状态线程、睡眠计数、温度记录、时钟资源报告、事件记录 |
| 头文件 | 声明与数据格式。每个头文件对应同名的 `.c`，各文件共用的在 `op8pep.h`。`common/cpu_demand.h`、`common/cpu_limit.h` 与 op8gov 共用 |
| [`firmware/acpi/pep/Op8Tree.asl`](../../../firmware/acpi/pep/Op8Tree.asl) | 启动镜像要加入的 SSDT |
| [`op8pep/`](./) | INF 与版本资源 |

## 构建

```sh
WDK=/path/to/Windows\ Kits/10 sh drivers/power/op8pep/build.sh          # 编译并链接 → op8pep.sys（未签名）
WDK=/path/to/Windows\ Kits/10 sh drivers/power/op8pep/build.sh --check  # 只编译
```

- 需要 clang（目标 `aarch64-pc-windows-msvc`）、lld-link、llvm-rc、llvm-cvtres，以及 WDK 10.0.26100（KMDF 1.15）。
- WDK 头文件的 include 大小写不一致，要在不区分大小写的文件系统上编译（Windows 或 macOS 默认 APFS）。
- 产物未签名。请用自己的测试证书签名，并开启测试签名后再加载。

## 与手机上版本的关系

- **手机上的日用版本是 1.2.21.0**（2026-12-24 起），由整理之前的源码构建。
- **本目录**是整理版：以 1.2.15.0 为底（提交 `72d5b3c` 可以逐字节重建那一版），删掉从不执行的代码，把嵌入的 `.inc` 改成普通源文件，重写注释；再加上之后日用版本增加的三项功能：显示旋转器的两个时钟（1.2.16.0）、MMCX 电源轨的 RPMh 投票（1.2.18.0）、外接显示器的时钟（1.2.21.0）。共用的看门狗代码（[common/watchdog.c](../../common/watchdog.c)）也修正过：取不到跨驱动的同步事件时不启动看门狗。
- **整理版还没有在手机上运行过。** 新增的三项在电脑上通过了 [`tests/`](tests/) 的检查。

整理时，1.2.15.0 的部分不再逐字节相同，所以改用编译器的中间代码逐个函数比对。保留下来的 295 个函数里，274 个完全相同，其余 21 个的差异都来自删掉的调用、字段和改名。改动最大的温度报告另外用 2000 万组随机输入比对，新旧结果一致。

## 安装与回退

op8pep 与 qcpep 匹配同一个硬件 ID（`ACPI\QCOM2519`），同一时间只能装一个。

1. 停用 qcpep 服务，把 op8pep 装到 `ACPI\QCOM2519`。INF 会把它设为开机启动；PEP0 的驱动堆栈里只要有一支不是开机启动，Windows 就不会把处理器交给 PEP。
2. 在启动镜像里加入 [`firmware/acpi/pep/Op8Tree.asl`](../../../firmware/acpi/pep/Op8Tree.asl)。
3. 同时装上 [op8gov](../op8gov/)，否则没有驱动执行 CPU 的频率要求。

回退时把 `ACPI\QCOM2519` 换回 qcpep，并从启动镜像去掉 `PEP0.OPPM`。如果也去掉 GPU0 的 `_DEP`，GMU 时钟要改由 UEFI 打开。

设置在 `HKLM\SYSTEM\CurrentControlSet\Services\op8pep\Parameters`，说明见 [`src/feature.c`](src/feature.c) 开头。驱动把记录写在同一个键的 `Status_*`，格式写在各源文件开头。

## 来源

- 代码为自写，没有使用高通源码。向 qcdx、qcsmmu 提供的接口，是对照原厂驱动的行为实现的。
- PoFx 通知的用法参考了 WDK 的 `pepfx.h` 和 [NikkaGames/QualcommPEP](https://github.com/NikkaGames/QualcommPEP)（MIT，SM8845），没有复制代码。
- 寄存器与平台数值来自 Linux 的 SM8250 驱动与设备树（`gcc-sm8250.c`、`gpucc-sm8250.c`、`qcom-cpufreq-hw.c`、`qcom_stats.c`、`msm_qmp.c` 等）。
