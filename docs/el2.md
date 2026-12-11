# EL2 firmware results (RAM boot)

**English summary.** On the development IN2010 the board firmware runs at EL2 instead
of being kept at EL1 by Qualcomm's QHEE hypervisor. This page records only the
observed results and their limits. The implementation is version-specific and is not
documented here.

对象为一加 8 IN2010（instantnoodle / SM8250）。本文只记录**开发机在 RAM 启动下**的实测结果；实现方式与版本相关位址不在本仓库发布。

## 实测结果

| 项目 | 观测值 |
| --- | --- |
| 固件特权层 | `CurrentEL = 0x8`（EL2），不是 EL1 |
| EL2 例外记录器 | 故意触发异常可被捕获（`ESR` / `ELR` / `CurrentEL` 均有记录） |
| 固件自身发布的 ACPI 表 | QHE2 表 2532 字节 |
| 记忆体初始化与页表 | SEC 记忆体初始化与 `ArmConfigureMmu` 填表在 EL2 完成 |
| HOB / PHIT | 900E dump 的 PHIT 正常，`EfiMemoryTop = 0xb4500000` |
| SMMU 规模 | `NUMSMRG = 150`（EL1 下同一读数为 87） |
| 桌面 | Windows 11 ARM64 在 EL2 下进入桌面 |
| Wi-Fi | QCA6390 在 EL2 下可上网；实网测速约 440 Mbps 下行 / 100 Mbps 上行 |
| GPU | Adreno 650 的 D3D11.1 离屏绘制与 64×64 像素回读通过 |
| Hyper-V / VBS | 见 [hyperv.md](hyperv.md) |

## 使用范围与限制

- **只在 RAM 启动验证过**：以 `fastboot boot` 载入，没有写入任何分区。
- **版本相依**：结果对应本机的 `TZ.XF.5.8-00274`；其他固件版本需重新验证。
- **长期稳定性未验证**：没有做长时间开机、休眠/恢复或崩溃恢复的测试。
- **不是可发布的固件**：本仓库不包含完整的平台 DSC/FDF 集成与板级启动封装。
