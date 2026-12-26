# EL2 firmware results

**English summary.** On the development IN2010 the board firmware runs at EL2 instead
of being kept at EL1 by Qualcomm's QHEE hypervisor. Since 2026-12-11 the audio DSP and
the sensor DSP also run at EL2 (sound, rotation, ambient light), and the development
phone's boot partition holds this EL2 image as its daily system. This page records only
the observed results and their limits. The implementation is version-specific and is
not documented here.

对象为一加 8 IN2010（instantnoodle / SM8250）。本文只记录开发机的实测结果（2026-12-11 之前为 RAM 启动，之后 EL2 镜像已写入开发机的 boot 分区作为日用系统）；实现方式与版本相关位址不在本仓库发布。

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
| 音频 DSP（ADSP） | 在 EL2 下启动并与 Windows 驱动完成握手；扬声器播放零错误、零欠载 |
| 传感器 DSP（SLPI） | 在 EL2 下启动，传感器会话建立；加速度与环境光有数据，屏幕随手机自动旋转（机主确认） |
| 亮度 | 滑杆 0–100 单调变亮（GPU0 `BLCP`，见 [firmware/acpi/gpu](../firmware/acpi/gpu/README.md#brightness-gpu0blcp)；EL1 同样适用） |
| 设备管理器 | 与同机 EL1 系统相比没有新增问题设备 |
| Hyper-V / VBS | 见 [hyperv.md](hyperv.md) |

## DSP 在 EL2 下的变化（2026-12-11）

在 EL1 时，QHEE 除了把 Windows 关在 EL1，还替各 DSP 子系统做两件事：在 TrustZone 验证完子系统镜像之后，把子系统放出重置；以及为子系统自己的内存访问建立 SMMU 串流配置。接管 EL2 之后这两件事没有人做，所以 ADSP 与 SLPI 的镜像虽然通过验证，却一直停在重置中（之后的一轮放出重置但缺少串流配置，系统逐渐变慢后卡死）。

现在这两件事改由板级固件与驱动在 EL2 下补做：TrustZone 的镜像验证完全不变，只在验证成功之后才放出重置；串流配置在固件交接时一次建好，来源是 QHEE 原有的配置记录和手机自身设备树里的 `iommus`，不手抄数值；驱动在 EL2 下只核对配置存在，不写 SMMU。

| 观测点 | 之前（EL2） | 之后（EL2） |
| --- | --- | --- |
| ADSP | 停在重置，音频端点无声 | 启动后约 19 ms 完成握手，播放零错误 |
| SLPI | 停在重置，无传感器数据 | 约 21 s 建立传感器会话，加速度、光感有数据 |
| SMMU 故障记录 | — | 整个测试期间全局与上下文故障寄存器均为 0 |

其他子系统（CDSP、调制解调器）在 EL2 下尚未启动。

## 使用范围与限制

- **写入分区**：2026-12-11 之前只在 RAM 启动（`fastboot boot`）验证。之后先做两轮 RAM 启动（一轮是同配置加测试看门狗的镜像，一轮是完全相同的镜像；各约 10 分钟，Hyper-V 开启，不挂调试器），再只写入开发机的 `boot_a`；写入后的首次正常开机仍在 EL2，Hyper-V 运行、两个 DSP 正常，槽位标记为启动成功。
- **版本相依**：结果对应本机的 `TZ.XF.5.8-00274`；其他固件版本需重新验证。
- **长期稳定性未验证**：没有做长时间开机、休眠/恢复或崩溃恢复的测试；日用使用从 2026-12-11 开始。
- **2026-12-17 起在 EL2 下可用**：USB 主机、外接显示、蜂窝与定位，路由由固件建立（[Op8Pkg](../firmware/Op8Pkg/README.md) 的 `QHEE_EL2_HOST_STREAMS`），结果见[硬件状态](hardware.md)。
- **尚未在 EL2 下验证**：CDSP。GPU 在 EL2 下使用驱动的非安全模式回退（受保护内容播放不可用）。
- **不是可发布的固件**：本仓库不包含完整的平台 DSC/FDF 集成与板级启动封装。
