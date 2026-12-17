# op8pep：自写的 PEP（平台电源扩展插件）

一加 8 IN2010（SM8250 / Kona）的 Windows Power Engine Plug-in。自 2026-12-15 起，它在开发机的日用系统中**完全取代**高通 PEP 驱动 qcpep（SC8180X / QC8150 版 `qcpep8250.sys`）。本目录是日用版本 **1.2.15.0** 的全部源码。

- 代码从零写成，没有高通源码。目录与文件名照 qcpep 断言字符串里的源路径排列；注释中的 `sub_…` 和偏移量，指 qcpep（stock `39fafcd6`）、Adreno 内核驱动（下称 qcdx）和 qcsmmu8250 中被对照的位置。
- PoFx 通知契约参考了 [QualcommPEP](https://github.com/NikkaGames/QualcommPEP)（MIT，SM8845）和 WDK `pepfx.h`；没有复制其代码。
- 平台数值来自 Linux SM8250（设备树、`qcom-cpufreq-hw.c`、`qcom_stats.c` 等）。

## 现在做什么

| 阶段 | 内容 | 版本 |
| --- | --- | --- |
| 1 | 照 qcpep 的方式注册 PoFx（PEP_INFORMATION V2、kernel information V2、Flags 1），读 `PEP0.STND` | 1.0 |
| 2 | 成为唯一 PEP（`ACPI\QCOM2519`），管理 qcpep 实际管理的三个设备：`\_SB.GPU0`（12 个组件、61 个 perf set）、`\_SB.MMU0`、`\_SB.MMU1`。GPU→CFG、GPU→DDR 两张 BCM 表照原厂的首次 Fill 交给 qcdx；提供 qcdx 用到的 qcpep 私有接口（`\Device\QCOM_PEPDriver`、经 AOP QMP 的 GPU ACD、`\Callback\PEPLTVRGFXRestrictionCB`） | 1.2.6–1.2.9 |
| 3 | GPU0 的 `PEP_DPM_PREPARE_DEVICE` 里，若 UEFI 没开 GMU 时钟，就照 Linux 的顺序打开（GPLL0 分频输出投票、RCG CFG 0x602 = 200 MHz、分支）；已开着就只读 | 1.2.10.0 |
| 4a | `\_SB.PEP0.OPPM = 1` 时，Windows 把 CPU0–7 的性能状态交给 op8pep。回答 PPM 通知；一个瞬时频率反馈计数器 = EPSS `DOMAIN_STATE & 0xff` × 19.2 MHz | 1.2.12.0 |
| 4b | 每次 `PERF_SET_STATE` 和心跳，把 Windows 要的三个域的频率行经 `\Callback\Op8In2010CpuDemandV1` 发给 op8gov。写 EPSS 和全部温度保护只在 [op8gov](../governor/)（不在本目录），两个驱动不会同时写 `PERF_STATE` | 1.2.13.0 |
| 5a | op8gov 的温度上限经 `\Callback\Op8In2010CpuLimitV1` 回来；上限变化时用 `PepWorkRequestPowerControl` + `GUID_PPM_PERF_CONSTRAINT_CHANGE` 告诉 Windows | 1.2.14.0 |
| 6a | 只读：AOSS 消息 RAM 的三笔睡眠统计（aosd、cxsd、ddr），写 `Status_SleepV1` | 1.2.15.0 |

不做的事：
- 不写 PMIC，不改电压，不发 PPP 消息；
- 不写 EPSS（调频由 op8gov 执行）；
- 还没有 RSC 睡眠（真正的 S0ix）；CPU 闲置由 Windows 按 DSDT 的 `_LPI` 自行处理，op8pep 对 LPI 通知回 FALSE。

## 文件

| 路径 | 内容 |
| --- | --- |
| `Framework/PEP/src/PEP_Driver.c` | DriverEntry、AddDevice、PrepareHardware：读参数 → ACPI 闸门 → 读 STND → 注册 PoFx → 写状态 |
| `Framework/PEP/src/PEP_Main.c` | `PoFxRegisterPluginEx`；包含 PPM 处理（`PEP_Ppm.inc`、`PEP_CpuPpm.inc`） |
| `Framework/PEP/src/PEP_DState_Mgmt.c` | DPM 通知：设备接管、组件 F 状态、perf set、空闲、PREPARE（`PEP_GmuPrepare.inc`）、工作项（`PEP_Work.inc`） |
| `Framework/PEP/src/PEP_Bcm.c` 及 `PEP_Bcm*.inc` | GPU 的 BCM 表与首次 Fill |
| `Framework/PEP/src/PEP_QcdxPrivate.c` | qcdx 使用的 qcpep 私有接口 |
| `Framework/PEP/src/PEP_ResourceInterface.c`、`acpi/SmmuResources.c` | 双 SMMU 的资源接口 |
| `Framework/PEP/src/PEP_SleepStats.inc` | 阶段 6a 的 AOSS 睡眠统计，记录格式见文件开头 |
| `Framework/PEP/src/PEP_Feature.c` | `Parameters` 注册表值与 `Status_*` 回写 |
| `Framework/PEP/src/PEP_Wd.c`、`common/op8wd.h` | 加入 EL2 测试固件的 APSS 看门狗（只在看门狗已开时加入，自己从不开启） |
| `Framework/PEP/src/acpi/` | ACPI 方法调用、STND 与设备数据、GPU F/P 状态表 |
| `gpu0-display/` | GPU0 显示组件的需求数据（D PMCL 与 SM8250 mdss 数值） |
| `epss/` | IN2010 的 EPSS 拓扑与频率表读取 |
| `inc/` | 共用声明；`Op8CpuDemand.h`、`Op8CpuLimit.h` 是与 op8gov 共用的封包格式 |
| `acpi/Op8Tree.asl` | 日用启动镜像加入的 SSDT：GPU0 的 `_DEP`（依赖 PEP0，阶段 3 需要）与 `PEP0.OPPM = 1`（阶段 4） |
| `acpi/PepDesktop.asl` | 可选闸门 `PEP0.OP8A`：对象存在且不为 1 时 op8pep 不接管设备；没有这个对象时照常接管 |
| `acpi/PepExtra.asl` | 12-11 并存测试用的 SSDT：`\_SB.PEP8`（`ACPI\OP8P2519`），方法转发给 `\_SB.PEP0` |
| `package/op8pep.inf`、`package/version.rc` | KMDF 1.15 安装包（匹配 `ACPI\QCOM2519`，开机启动、`LoadOrderGroup=Base`）与版本资源 |

## 构建

```sh
WDK=/path/to/Windows\ Kits/10 sh driver/op8pep/build.sh          # 编译并链接 → op8pep.sys（未签名）
WDK=/path/to/Windows\ Kits/10 sh driver/op8pep/build.sh --check  # 只编译
```

- 需要 clang（目标 `aarch64-pc-windows-msvc`）、lld-link、llvm-rc、llvm-cvtres，以及 26100 WDK 的头文件和库：
  - `Include/10.0.26100.0`；
  - `Include/wdf/kmdf/1.15`；
  - `Lib/10.0.26100.0/km/ARM64`；
  - `Lib/wdf/kmdf/arm64/1.15`。
- WDK 头文件的 include 大小写不一致，要在不区分大小写的文件系统上编译（Windows 或 macOS 默认 APFS）。
- `build.sh` 里的开关就是日用版本的开关。开发树里还有 SPMI、BCL、EPSS 直写、RAM 镜像 GPU 启动等实验用的配置，没有收录。
- 用本目录构建得到的未签名文件 SHA-256 为 `f7eb65127621d213db387bf4368c2d6dc9390b6f9dc159111392c04d8d989240`，与开发机日用的 1.2.15.0 逐字节相同。
- 产物未签名。请用自己的测试证书签名，并开启测试签名后再加载。

## 安装与回退

op8pep 与 qcpep 匹配同一个硬件 ID，同一时间只能有一个。开发机的做法：
1. qcpep 服务停用，op8pep 绑定 `ACPI\QCOM2519`。
2. op8pep 为开机启动（`Start=0`、`Group=Base`）。PEP0 堆栈里任一驱动不是开机启动时，Windows 不会把处理器交给 PEP。
3. 启动镜像加入 `acpi/Op8Tree.asl` 的内容。

回退时把 `ACPI\QCOM2519` 换回 qcpep，并去掉 `OPPM`。阶段 3 依赖 GPU0 的 `_DEP`：去掉 `_DEP` 后，GMU 时钟必须仍由 UEFI 打开。

注册表 `HKLM\SYSTEM\CurrentControlSet\Services\op8pep\Parameters`：
- 设置：`OwnDevices`、`AcceptDevices`、`EvaluateStnd`、`WdJoin`、`GmuPrepare` 等，默认值见 `PEP_Feature.c`。
- 驱动回写的状态：`Status_*`，以 REG_BINARY 保存。包括 `Status_BcmDecisionV1`、`Status_CpuPpmV1`、`Status_SleepV1`、`Status_Log` 等，结构见 `inc/` 与各 `.inc` 文件开头。

## 真机记录（开发机，EL2 + Hyper-V）

| 日期 | 版本 | 结果 |
| --- | --- | --- |
| 12-11 | 1.0.2 / 1.1.0 | 第 1–10 轮：与 qcpep 并存成功；单独取代时 qcdx 打不开 SMMU 接口、清理路径 0xA。细节见本目录的 git 历史 |
| 12-14 | 1.2.6–1.2.8 | 补上 qcdx 的私有接口、照原厂的首次 Fill、`QUERY_CURRENT_COMPONENT_PERF_STATE`：op8pep 单独作为 PEP 进入桌面；1.2.8.0 回答 594/594 个请求，10 分钟浸泡通过 |
| 12-15 | 1.2.9.0 | 成为日用 PEP。阶段 2 验收：D3D 像素测试，每轮间隔 5 s 让 GPU 闲置再唤醒，10/10 通过 |
| 12-15 | 1.2.10.0 | 阶段 3：拿掉 UEFI 的 GMU 时钟后，GPU 仍由 op8pep 打开并通过 D3D 5/5；连同 GPU0 `_DEP` 成为日用 |
| 12-15 | 1.2.12–1.2.13 | 阶段 4：事件 55 的性能类型为 “Power Engine Plugin”。Windows 要的行跟着负载走（单核满载时三个域分别到 1805 / 2419 / 2842 MHz），op8gov 每个 tick 都照做（fallback 0）。成为日用 |
| 12-15 | 1.2.14.0 | 阶段 5a：开机温度上限期间，Windows 收到的约束变化全部完成；上限解除后回到 100 %。成为日用 |
| 12-15 | 1.2.15.0 | 阶段 6a：读到 aosd、cxsd、ddr 三笔统计。成为日用。日用待机 8 分钟中三笔次数都是 0：SoC 没有进入 AOSS 睡眠 |

## 未包含

- 启动镜像生成工具、真机测试脚本；op8gov 在 [../governor](../governor/)；
- 签名证书与已签名的二进制文件；
- qcpep、qcdx、qcsmmu8250 的二进制文件与反编译材料。

## 下一步

1. 6b-2：RSC 睡眠与唤醒（真正的 S0ix），需要对照 AOP 的契约。
2. 5b：大核域偶尔出现 `DOMAIN_STATE` 与所写行不符，先查清是 LMh 降频还是读取时机。
3. 视频：Venus 的电源、复位、时钟与带宽属于 GPU0 的组件 4（VIDEO）。日用系统的 [op8venus](../video/) 目前以 240 MHz 运行；更高的频率需要 op8pep 提高 MMCX 的电压，尚未实现。
