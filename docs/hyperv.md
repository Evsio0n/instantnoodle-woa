# Hyper-V and VBS results at EL2

**English summary.** With the board firmware at EL2, Windows boots with Hyper-V as
its root partition and VBS running. This page records the observed results, including
the failure that preceded them. It does not describe how the platform is configured.

对象为一加 8 IN2010（SM8250）。本文只记录**开发机在 RAM 启动下**的实测结果，不记录实现方式；不涉及分区写入，也不分发厂商二进制。

## 结果

| 项目 | 观测值 |
| --- | --- |
| `HypervisorPresent` | `True` |
| VBS 状态 | `VirtualizationBasedSecurityStatus = 2`（enabled and running） |
| Hyper-V 服务 | `vmms`、`vmcompute` 均为 `Running` |
| 系统自述 | `systeminfo`："A hypervisor has been detected. Features required for Hyper-V will not be displayed." |
| 逻辑处理器 | 8 个（root partition 建立后全部上线） |
| 固件 ACPI | QHE2 表 2532 字节（表明固件在 EL2 发布） |
| SMMU 规模 | `NUMSMRG = 150`（EL2 真实值；EL1 下为 87） |

## 之前的失败与变化

在同一硬件、同一 RAM 启动方式下，加入平台侧的交握之前，机器在 `ExitBootServices` 之后约十几秒自行重置。事后从 DRAM 读出的记录显示 Windows 的 hypervisor 已载入并在 EL2 执行，但卡在一个致命的 hypervisor 初始化错误上，参数指向 PSCI 的 `MEM_PROTECT`（`0x84000013`）且返回值为 `NOT_SUPPORTED`。

加入交握之后：

| 观测点 | 之前 | 之后 |
| --- | --- | --- |
| `MEM_PROTECT` 在 hypervisor 内的返回值 | `-1`（致命） | `0`（自然返回，未修改任何暂存器） |
| 机器行为 | 约十几秒后自行重置 | 进入桌面，hypervisor 与 VBS 保持运行 |

## 使用范围与限制

- **只在 RAM 启动验证过**：没有写入任何分区，也不改动 Windows 系统文件。
- **还需要一次无调试器的重现**：当前结果是在开发机挂调试器、并由主机定期重设看门狗的条件下取得；完全不带调试器的验证尚未完成。
- **个别 VBS 服务未启用**：`VBS status = 2` 只表示隔离层在运行；HVCI、Credential Guard 等需要另外的策略设定。
- **与固件版本相关**：结果对应本机的 `TZ.XF.5.8-00274`，其他版本需重新验证。
