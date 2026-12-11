# Hyper-V and VBS at EL2

**English summary.** With the firmware at EL2 (see [el2.md](el2.md)), Windows still
failed to start its own hypervisor: `hvaa64` aborted because the platform's PSCI
`MEM_PROTECT` call returned `NOT_SUPPORTED`. The secure monitor does implement the
call, but it stays disabled until a SIP SCM command (`0x42000608`) turns it on. The
firmware issues that command once before `ExitBootServices`; afterwards `MEM_PROTECT`
succeeds naturally and Windows boots with Hyper-V and VBS running. Results are RAM
boots of the development IN2010.

对象为一加 8 IN2010（SM8250）。这一页记录的是**开发机在 RAM 启动下**得到的结果，不涉及任何分区写入，也不分发厂商二进制。

## 症状

固件已经运行在 EL2（`CurrentEL = 0x8`、QHE2 ACPI 表 2532 字节），但启动 Windows 时：

- 机器在 `ExitBootServices` 之后约十几秒自发重置；
- 事后读 DRAM（900E dump）可以发现 `hvaa64` 的映像与 `KeRaiseSystemError` 记录；
- 错误码为 `0x22`，参数 `p3 = 0x84000013`（PSCI `MEM_PROTECT`）、`p4 = -1`。

也就是说：Windows 的 hypervisor 已经载入并在 EL2 执行，但在建立 root partition 时被 PSCI `MEM_PROTECT` 的 `NOT_SUPPORTED` 挡住。

## 为什么会被挡住

`MEM_PROTECT` 只有在 root partition 拿到 **VTL1（VSM）** 时才会被调用，用途是「重置前把受保护的记忆体清掉」，防止冷启动攻击（Arm BBSR、Google pKVM 都采用同一模式）。在这台机器上：

- TrustZone 的 `PSCI_FEATURES` **声称支持** `MEM_PROTECT`；
- 真正调用时却回 `-1`。

静态分析（对 TZ 映像，`TZ.XF.5.8-00274`）显示原因很具体：

1. EL3 的 SMC 入口只自行处理极少数 ID，其余（含 PSCI）转给 secure-EL1 的 TZ 核心；
2. PSCI 分派器按 `fid & 0xffff` 查表分派，`0x13` 进入 `MEM_PROTECT` 处理器；
3. 该处理器先读 TZ RAM 里的一个旗标，**旗标为 0 就直接回 `-1`**，我们看到的正是这一条；
4. `PSCI_FEATURES` 走的是另一条表，**不看这个旗标**，所以出现「说支持、调用却拒绝」的矛盾。

旗标在整个 TZ 里只有一个写入点：**SIP 服务的 service 6 / command 8**，以 `smc #0`、`x0 = 0x42000608`、`x1 = 0` 调用（`x1` 必须正好为 0，否则回 `-10`）。该处理路径**不检查调用者的 EL**，因此在 EL2 的固件也能调用。

## 修法

固件在 `ExitBootServices` 的最后（看门狗武裝之后、发布 QHE2 之前）发一次该 SCM：

```c
X0 = 0x42000608;   // SIP, service 6, command 8
X1 = 0;            // no arguments
smc #0
```

之后 `hvaa64` 的 `MEM_PROTECT` 就会自然返回非负值（实测 `x0 = 0`），不再触发致命错误。**不需要修改 Windows 的任何文件，不需要在 EL3 上做任何事，也不需要执行期改暂存器。**

## 实测证据

| 证据 | 内容 |
| --- | --- |
| SCM 记录（固定 DRAM） | `MPSC`：`fid = 42000608`、已返回、`x0 = 0`、`done` 标记 |
| hypervisor 断点 | `hv+0x2737c8`（`tbz w0,#31`）：`x0 = 0`，是**自然回传**，没有改任何暂存器 |
| Windows | `HypervisorPresent = True`、`VBS status = 2 (running)`、`vmms`/`vmcompute` 运行 |
| 系统自述 | `systeminfo`：`A hypervisor has been detected` |
| EL2 旁证 | `NUMSMRG = 150`（EL2 真实 SMR 数；EL1 下只有 87），`QHE2 = 2532` 字节 |

## 交握语义（尚未实作）

这个 SCM 是**交握**而不是单纯开关：

- 若 PMIC 暂存器 `0x6009` 的 bit 7 已经是 1（表示上一次开机启用过保护、却没有正常关机/清记忆体），SCM 会回 `1`；
- 依约定，**由发起方负责清记忆体**；TrustZone 自己不清。
- 因此完整的修正还需要「回传 1 时清掉可用记忆体」这一步。规划中对齐 EDK II 的 TCG MOR 模式：在记忆体地图完整后清 `EfiConventionalMemory` 区段，并记录字节数与耗时。

目前状态：SCM 呼叫已实作并验证；**清记忆体这条路尚未实作**，也还没有被触发过（现有测试中 SCM 都回 0）。

## 调试手段

开发过程中，用 **USB 上的核心/hypervisor 调试器（KDNET over USB EEM）** 在 `ExitBootServices` 之后读取 hypervisor 的回传值，并由主机每隔数秒重设看门狗，使机器活到桌面：

- 核心侧需要先让 `qcsmmu8250` 之后仍保有 USB（DWC3，SID 0）的 SMMU 路由，否则驱动一启动就会用错误中断淹没 CPU；
- 这是**开发工具**，不是产品路径：正常使用时不需要调试器。

本仓库不分发调试金钥、调试用的 BCD 副本或任何厂商二进制。

## 未验证 / 限制

- **无调试器重现**：尚未在完全不挂调试器、也不武裝看门狗的建置上验证（这是下一个验收项）。
- **清记忆体路径**：未触发过（需要「上次未干净关机」的情境）。
- **900E 与 PMIC bit**：bit 设定时事后 dump 是否仍可读，尚未确认。
- **版本相依**：SCM 编号、旗标与分派逻辑均针对 `TZ.XF.5.8-00274`；其他固件版本需要重新确认。
- **VBS 服务**：`VBS status = 2` 只表示隔离层在运行；HVCI / Credential Guard 等个别服务需要另外的策略设定才能启用。
