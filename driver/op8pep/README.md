# op8pep：自写的 PEP（平台电源扩展插件）

一加 8 IN2010（SM8250 / Kona）的 Windows Power Engine Plug-in。目标是逐步取代开发机上运行的高通 PEP 驱动 qcpep（SC8180X / QC8150 版）。代码从零写成，没有高通源码：目录与文件名照 qcpep 断言字符串里的源路径排列，注释中的 `sub_…` 和偏移量指 qcpep、Adreno 内核驱动（下称 qcdx）和 qcsmmu8250 中被对照的位置。

当前是**阶段 2**：
- 只在 RAM 测试镜像里加载，日用启动不会碰到它；
- 不访问任何硬件（没有 MmMapIoSpace、GLINK/QMP、RPMh 或 PMIC），只有加入测试看门狗时例外；
- 唯一的 PEP 时，以“空管理者”身份接管 qcpep 原本管理的三个设备。

## 文件

| 文件 | 对应 qcpep 源文件 | 内容 |
| --- | --- | --- |
| `Framework/PEP/src/PEP_Driver.c` | `PEP_Driver.c` | DriverEntry、AddDevice、PrepareHardware：读参数 → ACPI 闸门 → 读 STND → 注册 PoFx → 写状态；之后 5 分钟内每 15 s、30 分钟内每 60 s 再写一次；SMMU 接口打开探测 |
| `Framework/PEP/src/PEP_Main.c` | `PEP_Main.c` | `PoFxRegisterPluginEx`：与 qcpep 相同的 PEP_INFORMATION V2（32 字节）、kernel information V2（0x58）、Flags 1；不注册 PPM 与 ACPI 处理程序 |
| `Framework/PEP/src/PEP_DState_Mgmt.c` | `PEP_DState_Mgmt.c` | DPM 通知。阶段 1 全部拒绝；阶段 2 接管 `\_SB.GPU0`、`\_SB.MMU0`、`\_SB.MMU1` 并立即完成全部通知 |
| `Framework/PEP/src/PEP_Feature.c` | `PEP_Feature.c` | `Parameters` 注册表值与 `Status_*` 回写 |
| `Framework/PEP/src/PEP_Utilities.c` | `PEP_Utilities.c` | 256 项内存日志环（KD：`dt op8pep!g_Op8Log`，也保存为 `Status_Log`） |
| `Framework/PEP/src/PEP_Wd.c` | — | 加入 EL2 测试固件的 APSS 看门狗，作为测试启动的自动退出路径 |
| `Framework/PEP/src/acpi/AcpiObject.c` | `acpi/AcpiObject.c` | 通过 KMDF 默认 I/O target 调用 `IOCTL_ACPI_EVAL_METHOD_EX`，逐项检查输出边界 |
| `Framework/PEP/src/acpi/Acpi_DeviceData.c` | `acpi/Acpi_DeviceData.c` | 读取 PEP0.STND 及其列出的各设备方法，记录 DEVICE 路径和 COMPONENT 数量 |
| `inc/op8pep.h` | — | 共用声明、日志事件、状态结构 |
| `common/op8wd.h` | — | 板级 DSP 驱动共用的看门狗加入与喂狗代码（只用于 EL2） |
| `acpi/PepExtra.asl` | — | 测试镜像附加的 SSDT：`\_SB.PEP8`（`ACPI\OP8P2519`），方法转发给 `\_SB.PEP0` |
| `package/op8pep.inf` | — | KMDF 1.15 安装包，只匹配 `ACPI\OP8P2519` |

## qcpep 实际管理的范围

在开发机日用系统上做的 PoFx 状态回放结果：
- PoFx 中共有 26 个设备，qcpep 只接管其中三个：
  - `\_SB.GPU0`：12 个组件、61 个 perf state set，涵盖显示 MDP、Adreno、旋转、视频、加密和 6 个外部显示的复位、电源开关、时钟和带宽；
  - `\_SB.MMU0`：应用 SMMU；
  - `\_SB.MMU1`：图形 SMMU。
- 其余 23 个设备没有 PEP，由 PoFx 自行处理，包括 CPU、UFS0、PCI0 和 USB 角色切换 `URS0`。

另外两个驱动直接使用 qcpep 的私有接口：
- qcdx：
  - 打开设备接口 `55beca03-ba2c-4fbc-9efc-ee8eca56f0c7`，发送 IOCTL `0x88882098`；
  - 查询接口 `99f8bbdb-5b65-444b-adbe-5b87efedd76c`；
  - 使用 `\Device\QCOM_PEPDriver` 和 `\Callback\PEPLTVRGFXRestrictionCB`。
- qcsmmu8250：
  - 等待 `55beca03…` 出现，再取得 `99f8bbdb…` 的函数表；
  - 没有 qcpep 时，函数表中的一个电源函数为空。

## 测试方式

op8pep 只在 RAM 测试镜像中运行，日用 boot_a 的固件与 ACPI 不变。测试镜像由开发用的镜像生成工具产生，该工具不在本仓库中。

- **并存镜像。** 加入 `PepExtra.asl`；PEP0 仍是 `QCOM2519`，由 qcpep 驱动。op8pep 作为第二个 PEP 注册，拒绝所有设备。
- **独占镜像。** 在并存镜像基础上做三处修改：
  - PEP0 的 `_HID` 改为没有驱动的 `OP8X2519`；
  - MMU0 和 MMU1 的 `_DEP {\_SB.PEP0}` 改名为 `XDEP`；
  - `PEP8.OP8A` 改为 1（等长替换，并重算校验和）。

  这时 op8pep 是唯一的 PEP。只有 `OP8A = 1` 且注册表 `OwnDevices` 不为 0 时，它才接管设备。因此并存镜像中不会出现同一设备有两个 PEP 管理者。
- **退出路径。** EL2 测试固件在 ExitBootServices 时启动 31 s 的 APSS 看门狗。op8pep 与 DSP 驱动用同一套代码（`common/op8wd.h`）加入喂狗：
  - 只在看门狗已经开启时加入，自己从不开启；
  - 最多喂 12 分钟；
  - 系统的 DelayedWorkQueue 30 s 不动就停止喂狗。

  测试镜像的复位目标是 bootloader，所以卡死或蓝屏都会回到 fastboot，再由测试脚本继续进入日用系统。

注册表 `HKLM\SYSTEM\CurrentControlSet\Services\op8pep\Parameters`：
- 设置：`OwnDevices`（默认 1）、`EvaluateStnd`（默认 1）、`WdJoin`（默认 1）。
- 驱动回写的状态：`Status_Registered`、`Status_Dpm*`、`Status_Own`、`Status_Ids`（PoFx 传入的每个设备 ID）、`Status_SmmuProbe`、`Status_Log` 等，以 REG_BINARY 保存，结构见 `inc/op8pep.h`。

## 真机记录（2026-12-11，开发机，EL2 + Hyper-V 测试镜像）

| 轮次 | 镜像 / 驱动 | 结果 |
| --- | --- | --- |
| 1–5 | PEP0 改为 `OP8P2519` | 新设备要等用户态设备安装（内核时间约 29 s）才加载 op8pep，31 s 测试看门狗先触发。改用附加的 `\_SB.PEP8` |
| 6 | 并存，1.0.2.0 | 进入桌面。op8pep 在 PnP 期间 6 ms 内完成 STND 读取与注册；两个 PEP 同时注册成功；op8pep 拒绝全部 PREPARE；上面的 PoFx 回放来自这一轮 |
| 7 | 独占，1.0.2.0 | op8pep 正常（12.6 s 加载、13.3 s 注册，PREPARE 43 次、REGISTER 4 次，全部拒绝）。启动 SLPI/ADSP 的板级服务依赖 qcpep 服务，没有启动。166 s 时 bugcheck 0xA：qcdx 启动失败后，清理路径等待一个从未初始化的 KMUTEX |
| 8 | 独占，板级服务依赖只留 qcsmmu | DSP 链正常启动；qcdx 仍然启动失败，0xA 同上 |
| 9 | 独占，1.1.0.0（空管理者） | 闸门打开，但没有接管任何设备：PoFx 传入的 DeviceId 是设备实例 ID（GPU0 为 `ACPI\QCOM253A\0`），不是 ACPI 路径。详见下文 |
| 10 | 独占，按实例 ID 匹配并记录 | RAM 启动后 2 分 51 秒回到 fastboot，与第 9 轮相同；数据尚未整理 |

第 9 轮从完整内存转储中读出 qcdx 的内部错误环，结果如下：
- `InitSMMUDisplay` 对每个 SMMU 客户端等待 SMMU 设备接口出现并打开，每次最多 30 s。四次等待（MMU1 一次、MMU0 三次）全部超时。
- 随后建立页表时拿到空的 SMMU 句柄，依次记录错误码 2076 → 11716 → 12345 → 2157（STATUS_INVALID_PARAMETER），启动失败，进入会触发 0xA 的清理路径。
- MMU0 的接口在内核时间约 26 s 时已经出现（第 8、9 轮板级服务都收到了到达通知），所以失败发生在 qcdx 打开 SMMU 设备这一步。这条回调路径不记录错误。
- 第 10 轮的驱动每 15 s 按 qcdx 的方式重复一次列出接口并打开（IoGetDeviceInterfaces，再以 GENERIC_READ | GENERIC_WRITE 调用 IoGetDeviceObjectPointer），结果保存在 `Status_SmmuProbe`。

## 构建

```sh
WDK=/path/to/Windows\ Kits/10 sh driver/op8pep/build.sh          # 编译并链接 → op8pep.sys（未签名）
WDK=/path/to/Windows\ Kits/10 sh driver/op8pep/build.sh --check  # 只编译
```

- 需要 clang（目标 `aarch64-pc-windows-msvc`）、lld-link，以及 26100 WDK 的头文件和库：
  - `Include/10.0.26100.0`；
  - `Include/wdf/kmdf/1.15`；
  - `Lib/10.0.26100.0/km/ARM64`；
  - `Lib/wdf/kmdf/arm64/1.15`。
- WDK 头文件的 include 大小写不一致，要在不区分大小写的文件系统上编译（Windows 或 macOS 默认 APFS）。
- 开发机上用本目录的源码与脚本构建，得到的未签名文件 SHA-256 为 `01d1b7fd192c1383995e3c278f28cbea920bd1d9e43a9c533d82f9cca46da405`，与第 10 轮上机的版本逐字节相同。
- 产物未签名。请用自己的测试证书签名，并开启测试签名后再加载。

## 未包含

- 测试镜像生成工具与真机测试脚本；
- qcpep、qcdx、qcsmmu8250 的二进制文件与反编译材料。

## 下一步

1. 整理第 10 轮的数据：SMMU 打开失败时的状态码，以及 PoFx 实际传入的设备 ID。
2. 根据结果，为 qcsmmu 和 qcdx 提供它们需要的 qcpep 私有接口，或者查清 SMMU 设备为什么拒绝 qcdx 打开。
3. USB 暂不处理：qcpep 本身不管理 `URS0`，等 USB 驱动完成后再看是否需要 PEP 接管。
