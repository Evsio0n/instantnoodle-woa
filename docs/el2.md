# EL1 → EL2 firmware takeover (RAM boot)

**English summary.** Qualcomm's QHEE hypervisor owns EL2 and keeps the firmware and
Windows at EL1. This page describes taking EL2 away from QHEE during the SEC phase,
while the EL1 MMU is still off, so that the board firmware itself runs at EL2. The
mechanism is version-specific: the addresses below were verified against the
`TZ.XF.5.8-00274` bundle of this IN2010. Results were obtained with RAM boots only
(`fastboot boot`); no partition is written.

对象为一加 8 IN2010（instantnoodle / SM8250，`TZ.XF.5.8-00274`）。这里记录的是**开发机在 RAM 启动下**的 EL2 接管机制与实测结果，不是可直接发布的完整固件。相关成果（Hyper-V / VBS）见 [EL2 上的 Hyper-V 与 VBS](hyperv.md)。

## 为什么要接管 EL2

QHEE 在开机时占用 EL2，把 UEFI 和 Windows 压在 EL1。只要固件停在 EL1：

- Windows 无法运行自己的 hypervisor（Hyper-V 需要一个真正的 EL2）；
- Linux 侧无法跑 KVM；
- 一部分依赖 EL2 的调试与隔离手段不可用。

QHEE 没有「让出 EL2」的接口，但它的 system call 分派机制可以被复用：把一段 payload 放进它的 syscall 槽、改掉 handler 指针、再触发同一个 SMC，QHEE 就会**在 EL2 执行我们的代码**。

## 为什么必须在 SEC、而且 EL1 MMU 必须关闭

QHEE 的 KP（kernel protection）fault handler 会依 `SCTLR_EL1.M` 分流：

| `SCTLR_EL1.M` | QHEE 行为 | 结果 |
| --- | --- | --- |
| `1`（MMU 开，DXE/Windows 阶段） | 用 `AT S1E1W` 从 EL2 依 EL1 页表转换 | 走不到 UEFI 页表，hypervisor 崩溃 |
| `0`（MMU 关，SEC/PrePi） | VA 直接当作 IPA | 正常 unprotect 路径，成功 |

`mem-protect` 这一步会把当时的 `SCTLR_EL1.M` 记进 QHEE 内部（`byte_800AAA18`），后续 KP handler 就按这个记录值分流。所以接管只能发生在 SEC、EL1 且 MMU 关闭的窗口内。

## 五个步骤

实现位于 `KonaPkg/Library/PlatformSecLib/QheeEl2.c`（`QheeEl2Handoff`），payload 位于同目录的 `AArch64/QheePayload.S`。

1. 在固定 DRAM 位址建立 RTIC MP blob（`0xB2C00000`）与 DTB（`0xB2C01000`）。
2. `SMC 0x02001901`（RTIC notify）：QHEE 解析 blob，并把 syscall page 映射给 HLOS（只读）。
3. `SMC 0x02001904`（mem-protect）：QHEE 记录 `SCTLR_EL1.M = 0`。
4. 成对的 `stp xzr, xzr, [fault slot]`：成对存取让 `ESR_EL2.ISV = 0`，QHEE 的 KP handler 才会解除该页的写保护。
5. 把 payload 写进 syscall 槽（`0x80094688`）、把 `0x02000601` 的 handler 指针（`0x80094260`）指向它，再 `SMC 0x02000601` 触发。

第 4 步之前写入会失败（页面仍是只读），第 5 步必须在第 4 步之后。

## 关键位址（仅适用于 `TZ.XF.5.8-00274`）

| 名称 | 位址 |
| --- | --- |
| syscall page | `0x80094000` |
| `0x02000601` entry | `0x80094250` |
| 其 handler 指针（entry + 0x10） | `0x80094260` |
| payload 槽（可用约 0x978 字节） | `0x80094688` |
| paired STP 的 fault slot | `0x80094A80` |
| QHEE 的 `VBAR_EL2` | `0x80093000` |
| MP blob / DTB（我们自选的固定 DRAM） | `0xB2C00000` / `0xB2C01000` |
| 固件镜像（FD） | `0x9FC00000` + `0x300000` |

换一个 TZ/hyp 版本时这些位址会整体位移，必须重新确认；不要直接套用到其他机型。

## payload 做什么

payload 在 QHEE 的 EL2 环境里执行，任务是让固件能以 EL2 身分跑起来：

1. 走 QHEE 自己的 EL2 页表，把固件所在的兩個 2 MiB block（`0x9FC00000`、`0x9FE00000`）改成可执行（清 PXN/XN、`AP=00`、`AF=1`），并清 `SCTLR_EL2.WXN`。
2. 重设 QHEE 留下的 EL2 状态：`HCR_EL2 = 0x80000000`（只留 RW）、清 `CPTR_EL2`、`MDCR_EL2`、`VTTBR_EL2`、`CNTVOFF_EL2`、`CNTHP_CTL_EL2`。
3. 切到 UEFI 的 stack，关 EL2 MMU/cache（`SCTLR_EL2 = 0x30C50830`，M=0），跳 `_ModuleEntryPoint`。

`_ModuleEntryPoint` 之后会侦测到自己在 EL2，改走 `SetupExceptionLevel2()` 分支，建立 EL2 的 `HCR/SCTLR/CNTHCTL/CPTR` 并继续执行 SEC。

**不要做**：在 payload 里自建 EL2 页表并切 `TTBR0_EL2`（会让 QHEE 之后的 handler 失效）；也不要尝试把 EL2 页表建在 QHEE 保护中的页。

## 实测结果

| 项目 | 结果 |
| --- | --- |
| EL2 身份 | 固件内 `CurrentEL = 0x8`；EL2 例外记录器可用（故意 `brk #1` 能捕获 `ESR`/`ELR`） |
| 记忆体初始化与页表 | SEC 记忆体初始化、`ArmConfigureMmu` 填表在 EL2 完成 |
| HOB list | 900E dump 的 PHIT 正常（`EfiMemoryTop = 0xb4500000`） |
| 桌面 | Windows 11 ARM64 在 EL2 下开进桌面 |
| Wi-Fi | QCA6390 在 EL2 下可上网（实网测速约 440/100 Mbps） |
| GPU | Adreno 650 D3D11.1 离屏绘制与像素回读通过 |
| Hyper-V / VBS | 见 [hyperv.md](hyperv.md)：`HypervisorPresent=True`、VBS running |

## 已知限制

- **版本相依**：所有位址只适用于本机的 `TZ.XF.5.8-00274`。
- **只在 RAM 启动验证过**：没有写入 boot 分区；开发时用 `fastboot boot` 载入。
- **接管后 QHEE 不再服务**：SMC 直通 EL3、stage-2 关闭，原本由 QHEE 代理的 SMMU stage-2、部分 PSCI 转发都要在固件/DXE 层自行补齐。
- **payload 不建立 EL2 页表**：沿用 QHEE 的，只把固件区改可执行。
- **固定 DRAM 记录**：调试用的进度记录写在 TRACE 窗口（`0xC0000000–0xC0001FFF`），供 watchdog 强制重置后的 900E dump 读取；这类记录不应出现在正式建置。
