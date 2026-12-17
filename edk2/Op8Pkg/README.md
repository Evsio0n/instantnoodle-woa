# Op8Pkg — OnePlus 8 (instantnoodle, SM8250) EL2 board package

**English summary.** An EDK II package carrying the OnePlus 8 board's EL2 work: the
SEC-stage library that brings the firmware up at EL2, a DXE driver that hands over the
APPS SMMU and publishes the board's QHE2 ACPI table at EL2, a fixed-DRAM record map for
post-mortem reading, and the RAM-test build switches used on the development phone.
All switches default to 0, so a build that does not pass them is unchanged. The package
is board code for a RAM-boot development image, not a complete firmware.

一加 8 IN2010 的 EL2 板级包。全部开关预设为 0；不传旗标的建置不会启用任何 EL2 行为。相关实测结果见 [docs/el2.md](../../docs/el2.md) 与 [docs/hyperv.md](../../docs/hyperv.md)。

## 内容

| 路径 | 内容 |
| --- | --- |
| `Op8Pkg.dec` / `Op8Pkg.dsc.inc` | 包定义、`Op8Lib` 类别、组件清单 |
| `Include/Op8Records.h` | 所有固定 DRAM 记录的唯一来源（位址、大小、tag）；`asm` 标注的值 `.S` 也能直接用 |
| `Include/Op8El2Config.h` | `QHEE_EL2_*` 开关的 `#ifndef` 预设（全部 0）与互斥 `#error` |
| `Include/Op8Hob.h` | SEC → DXE 的 HOB 定义 |
| `Include/Protocol/Op8DxeCoreHook.h` | DxeCore 与 `Op8El2Dxe` 之间的挂勾协议 |
| `Library/Op8SecLib/` | SEC 阶段用的实例（`PlatformSec.c`、EL2 进入程序、payload、向量） |
| `Library/Op8SecHookLib/` | `SecPlatformHookLib` 的实作：SEC 阶段的记录与例外向量 |
| `Library/Op8Lib/` | 共用工具：SCM/SMC、EL 判断、记录写入与清理、看门狗、临时映射、区间清零 |
| `Drivers/Op8El2Dxe/` | EL2 驱动：SMMU 交接、QHE2、GPU 记录、PON、看门狗、USB、stream 路由、MEM_PROTECT 交握与清 RAM、探针 |
| `Tools/op8records.py` | 解析 `Op8Records.h`：`list`、`check`（对照事后读取工具）、`json` |
| `Tools/op8streams.py` | 由手机 vendor DT 产生 `Op8DtStreams.h`（checked in，不手改） |

## 整合到 Mu-Silicium

本包需要三处上游改动，全部以 patch 形式放在 [`patches/`](patches/)。基线是本仓库 [edk2/UPSTREAM](../UPSTREAM) 钉住的 Mu-Silicium 提交与它当时的 `Mu_Basecore`。

```sh
git clone https://github.com/Project-Silicium/Mu-Silicium.git Mu-Silicium
git -C Mu-Silicium checkout --detach e51cd877e31c8fbb322032dc4cb6715e83d25ad3
git -C Mu-Silicium submodule update --init Mu_Basecore

# 1) SiliciumPkg 新增 SecPlatformHookLib 类别与其呼叫点
git -C Mu-Silicium apply --ignore-whitespace patches/0001-silicium-sec-platform-hook-lib.patch
cp -R patches/new/SecPlatformHookLib.h  Mu-Silicium/Silicon/Silicium/SiliciumPkg/Include/Library/
cp -R patches/new/SecPlatformHookLibNull Mu-Silicium/Silicon/Silicium/SiliciumNullPkg/Library/

# 2) DxeCore 的四个呼叫点
git -C Mu-Silicium/Mu_Basecore apply --ignore-whitespace patches/0002-mu-basecore-dxe-core-hooks.patch

# 3) 其余呼叫点的挂勾
git -C Mu-Silicium/Mu_Basecore apply --ignore-whitespace patches/0003-mu-basecore-hook-callers.patch
```

`--ignore-whitespace` 是必要的：开发树的行尾是 LF，本仓库钉住的上游基线是 CRLF，patch 的内容相同但行尾不同。

接着把 `Op8Pkg/` 放到 Mu-Silicium 的 `Platforms/OnePlus/` 下，并在板级平台里接三条线：

```ini
# 平台 DSC
!include Platforms/OnePlus/Op8Pkg/Op8Pkg.dsc.inc
[LibraryClasses.common.SEC]
  PlatformSecLib|Platforms/OnePlus/Op8Pkg/Library/Op8SecLib/Op8SecLib.inf
  SecPlatformHookLib|Platforms/OnePlus/Op8Pkg/Library/Op8SecHookLib/Op8SecHookLib.inf
```

```ini
# 平台 FDF：把驱动放进 FV，并在 APRIORI 里排在 Pcd 之后
INF Platforms/OnePlus/Op8Pkg/Drivers/Op8El2Dxe/Op8El2Dxe.inf
```

## 建置开关

全部定义在 `Include/Op8El2Config.h`，预设 0；只在 `-D` 或平台建置脚本里改成 1 才会启用。互斥关系在档内以 `#error` 检查。

| 开关 | 作用 |
| --- | --- |
| `QHEE_EL2_PSCI_PROBE` | SEC 阶段的 EL1 PSCI 探针，结果写入记录并等看门狗咬 |
| `QHEE_EL2_USB_PROBE` | EBS 前后的 USB30/PHY 状态与核心软重置测试 |
| `QHEE_EL2_USB_SID0_ROUTE` | EBS 最后重建 USB（SID 0）的 SMMU 路由，供 USB 核心除错使用 |
| `QHEE_EL2_DSP_STREAMS` | 由 `Op8DtStreams.h` 重建 OS 端 stream 路由（音讯、FastRPC） |
| `QHEE_EL2_VENUS_FW` | 在 EL2 下为视频固件（SID 0x2102）重建会翻译的 SMMU 路由，硬件视频解码需要；与 `QHEE_EL2_DSP_STREAMS` 同用，Windows 端见 [driver/pil](../../driver/pil/) |
| `QHEE_EL2_MEMPROTECT_SCM` | H2 时发送 MEM_PROTECT 交握，并按回传值决定是否清 RAM |
| `QHEE_EL2_MEMWIPE_FORCE` | 强制清 RAM（仅测试） |
| `QHEE_EL2_WDOG_BITE_MS` | 武装 APSS 看门狗，到点以 900E 取回现场 |
| `QHEE_EL2_PON_BOOTLOADER` | 下次开机回到 bootloader |
| `QHEE_EL2_ARM_DLOAD` | 准备 ResetSystem stub |
| `QHEE_EL2_DBG_UART` | 序列埠除错输出 |
| `QHEE_PROBE_MARKS` | 画面与 DRAM 的进度标记（预设随包为 1，正式建置请设 0） |

## 固定 DRAM 记录

所有位址集中在 `Include/Op8Records.h`，落在事后读取用的 TRACE 窗口（`0xC0000000–0xC0001FFF`，900E dump 会一起取出）。`Tools/op8records.py list` 会印出完整清单；`check` 用来对照事后读取工具实际读取的位址与大小。

主要记录：SEC 阶段的 epoch 与轮次、进度码、标记列、SEC 看门狗快照、EL2 例外向量记录、EL2 驱动各区块的执行结果（QHE2、SMMU、GPU、PON、看门狗、USB、MEM_PROTECT、清 RAM）。

## 使用范围与限制

- **RAM 启动的开发用代码**：未经完整平台整合与正式建置验证。
- **与固件版本相关**：部分常数只适用于本机的 TZ 组合，换版本需重新确认。
- **不是完整固件**：板级 DSC/FDF 整合、设备树与 RAM 启动封装不在本包内。
- **预设关闭**：所有开关预设均为 0，不传旗标的建置不受影响。

## 授权

本包原始部分采用本仓库的 [MIT 授权](../../LICENSE)；由 Project Mu / Mu-Silicium 衍生的档案沿用其上游授权，见各档档头。
