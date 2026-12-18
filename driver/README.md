# 日用系统的驱动

开发机（一加 8 IN2010）日用的 Windows 11 ARM64 上实际运行的自写驱动。源码只保留日用设置走到的路径：测试模式、诊断开关、试验代码和测试用的编译变体都已删掉；每个模块分成 `.c` 和只有声明的 `.h`。历史版本见 git 历史。

“上机”一栏：
- **相同**：用 [`build.py`](build.py) 从本目录编译，去掉签名、校验和与链接时间之后，与手机上日用的文件逐字节相同。
- **已试**：整理后与日用文件不再逐字节相同。改用编译器的中间代码逐个函数比对，差异都来自删掉的模式、开关和日志；再把本目录编出的文件换到开发机上，代替日用文件跑完日用检查（视频、Edge、USB、90 Hz、旋转、充电、声音、传感器），然后换回。`build.py` 记录的是这一版的哈希。

| 驱动 | 源码 | 作用 | 上机 |
| --- | --- | --- | --- |
| op8pep | [op8pep](op8pep/) | 自写的 PEP，装在高通 qcpep 的位置上，只覆盖一部分功能（自带 `build.sh`） | 整理前的源码相同，[说明](op8pep/README.md#与手机上版本的关系) |
| op8gov | [governor](governor/) | CPU 调频与温度上限，唯一写 EPSS 的驱动 | 相同 |
| op8pil | [pil](pil/) | GPU zap 与视频固件的加载、TrustZone 验证；EL2 下启动视频核心 | 已试 |
| op8venus | [video/op8venus](video/op8venus/) | Venus 硬件解码：H.264、VP9 | 已试 |
| op8dxv | [video/op8dxv](video/op8dxv/) | 把 D3D11 视频解码接到 op8venus 的用户态层 | 已试 |
| op8qrtr | [qrtr](qrtr/) | SLPI 与 ADSP 共用的 QRTR 服务目录，并依序启动两个 DSP | 已试 |
| op8adsp | [adsp](adsp/) | 音频 DSP：启动、播放、录音、功放 | 已试 |
| op8audio | [windows-audio](windows-audio/) | Windows 扬声器与麦克风端点 | 相同 |
| op8slpi | [slpi](slpi/) | 传感器 DSP：启动、FastRPC、传感器订阅 | 已试 |
| op8sens | [sensors](sensors/) | 把样本变成 Windows 传感器 | 已试 |
| Op8Bt | [bluetooth](bluetooth/) | QCA6390 蓝牙传输 | 已试 |
| op8dpp | [wlan-mac](wlan-mac/) | Wi-Fi 使用本机 persist 分区里的 MAC | 相同 |
| Sy771 | [input/touch](input/) | 触摸屏 | 已试 |
| PonWake | [input/power-key](input/) | 电源键唤醒 | 已试 |
| op8charge | [charger](charger/) | 充电控制器的电源与监测 | 已试 |
| op8usb | [usb](usb/) | USB 主机的 SMMU 路由与 OTG 供电 | 已试 |
| op8dpport | [typec](typec/) | USB-C 的 DisplayPort 连接器 | 已试 |
| op8pd | [typec](typec/) | USB PD 与 DP Alt Mode：常驻线程处理 DP 转接器的接入与拔出 | 不在日用，未试 |
| op8wd | [watchdog](watchdog/) | CPU 停转或中断风暴时主动蓝屏 | 已试 |
| Op8SmmuTrace、Op8PepPass | [filters](filters/) | 两支过滤驱动 | Op8SmmuTrace 相同，Op8PepPass 已试 |

日用系统另外使用高通的驱动。对 D3D11、D3D12 用户态驱动和 SMMU 驱动的修改见 [graphics](graphics/port.md#日用系统的修改)；本仓库不含任何高通文件。

下面这些目录不在日用路径上，保留作参考：
- [haptics](haptics/)：振动。日用版把这台手机的校准值写在代码里，所以这里保留从注册表读取校准值的版本；
- [audio](audio/)：功放诊断；
- [audio-dma](audio-dma/)：由 Windows 管理音频 DMA 的方案，尚未上机。

## 构建

```sh
python3 driver/build.py --wdk "/path/to/Windows Kits/10"             # 全部
python3 driver/build.py --wdk "/path/to/Windows Kits/10" op8gov      # 只编译一支
python3 driver/build.py --compare op8gov driver/build/op8gov.sys     # 与记录的版本比较
```

- 需要 clang、lld-link，以及 26100 的 WDK 头文件和库；所需目录见 `build.py` 开头。
- 要在不区分大小写的文件系统上编译。
- op8dxv 是 ARM64X，需要较新的 LLD（日用版用 23.1.5），用 `--lldx` 指定。
- 要得到“相同”的结果，编译器须为 Apple clang 21.0.0，链接器为 LLD 18.1.3。其他版本编出来的代码等价，但字节不同。
- 产物没有签名。请用自己的测试证书签名，并开启测试签名。
- 各目录里原有的 `.vcxproj` 仍可用于 Visual Studio，但日用文件不是用它们编译的。

## 服务设置

| 服务 | 启动方式 | 安装与设置 |
| --- | --- | --- |
| op8pep | 开机（0），`Group=Base` | INF，`ACPI\QCOM2519` |
| op8pil | 系统（1） | 根设备 `ROOT\OP8PIL`；`Parameters\Pas09Region`、`Pas13Region` 由安装环境写入 |
| op8dpp | 系统（1） | 传统服务 |
| op8qrtr | 自动（2） | 依赖 qcsmmu；`NativeLaunch=1` 时由它依序加载 op8slpi、op8adsp |
| op8slpi、op8adsp | 手动（3） | `Mode=6`；`Mode=3` |
| op8gov | 自动（2） | `Parameters`：`Mask=7`、`PeriodMs=40`、`MarginPct=125`、`DownHold=3`、`CoolDeciC=650`、`HotDeciC=700`、`GuardDeciC=750`、`StepMs=50`、`StepDeciC=15` |
| op8venus | 自动（2） | 传统服务；开发机上的服务名是 `op8vdec`；`Parameters\Trace=0` |
| op8audio、op8sens、op8dpport | 手动（3） | INF；根设备 `ROOT\OP8AUDIO`、`ROOT\OP8SENS`、`ROOT\OP8DPPORT` |
| Op8Bt、op8charge、PonWake、Sy771 | 手动（3） | INF；`ACPI\OPN0639`、`OPN0B08`、`OPN0B09`、`OPN0771` |
| Op8SmmuTrace | 手动（3） | 扩展 INF，`ACPI\OPN0F51` 的下层过滤 |
| Op8PepPass | 开机（0） | GPU0 的过滤驱动；开发机上的服务名是 `IntrTrace` |
| op8usb | 手动（3） | 由 `usb/usb-start.ps1` 先以 `Mode=2`、再以 `Mode=6` 启动 |
| op8pd | 手动（3） | 服务名 `op8pdk`；没有 `C:\op8\nodp` 时由 `usb/usb-start.ps1` 启动（开发机上有 `nodp`） |
| op8wd | 手动（3） | 登录前由计划任务启动；`ThresholdMs=8000`、`StormPer100ms=5000` |

自行准备的文件（都不在仓库里，也不要提交）：`C:\op8\adsp\`、`C:\op8\slpi\` 下本机的 DSP 固件与配置，`System32\drivers\op8venus\venus-in2010.mbn`（本机的视频固件）。

## 阅读注释

- `sub_…` 指被对照的高通驱动或 QHEE 里的函数，`文件:行号` 指 Linux 驱动的源码位置。
- 这些是单一机型的板级驱动：地址、中断和时钟都按 IN2010 写死。在别的手机上加载可能直接死机。

## 许可

- 默认 [MIT](../LICENSE)，以每个文件的 SPDX 行为准。
- [adsp](adsp/NOTICE.md)、[slpi](slpi/NOTICE.md) 与 `qrtr/hk_qrtr_wire.h` 移植自 instantnoodle-xnu，为 APSL-2.0。
- [video/op8venus](video/op8venus/NOTICE.md) 的缓冲计算和封包格式来自 Linux 的 venus 驱动，为 GPL-2.0-only；接口头文件 `op8venus_ioctl.h` 与 op8dxv 是 MIT。
