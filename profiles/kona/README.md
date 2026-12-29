# IN2010 日用候选

这是在 OnePlus 8 上一起使用的四个组件。构建工具只生成未签名的驱动和 INF 模板。所有命令都在仓库根目录执行。

| 输出 | 职责 | 配套条件 |
| --- | --- | --- |
| [op8pep.sys](op8pep) | CPU 三域调频、独立温控和视频时钟、带宽 | [固件交接表](../../firmware/acpi/in2010/README.md)、唯一的 EPSS 控制者 |
| [op8venus.sys](../../drivers/video/op8venus) | 服务名为 `op8vdec`，原生 HFI 解码，提供 Windows 性能计数 | op8pil、本机固件、视频 SMMU 路由、PCW 资源 |
| [op8dxv.dll](../../drivers/video/op8dxv) | ARM64X 版 D3D11 视频层，含 VP9 配对提交、按资源同步和图标修正 | 匹配的高通 KMD 和 UMD |
| [op8kgpio.sys](../../drivers/input/op8kgpio) | PM8150 按键控制器 | OPN0B10 与 ACPI0011 两张配套表 |

## 构建四个组件

1. 在安装了 Windows 11 SDK 10.0.26100.0 的开发者命令提示符中生成计数器资源。将生成目录带到交叉编译机，保留 `op8pcw.h` 和 `op8pcw.res`。使用 [清单源码](../../drivers/video/op8venus/op8venus.man)，不需要设备数据。

```bat
tools\prepare-pcw.cmd build\pcw
```

2. 在支持 ARM64 和 ARM64EC 的构建机上，准备 Windows Kits 10 根目录。需要 KMDF 1.15、ARM64 内核库和 SDK 的用户态头文件、库，建议使用大小写不敏感的文件系统。头文件分开存放时用 `--um-wdk` 指定 SDK 根目录。若 GPIO 类扩展库在别处，设置 `MSGPIOCLXSTUB` 为它的绝对路径。

```sh
export WDK="/path/to/Windows Kits/10"
export GPIO_LLD="/path/to/lld-19/lld-link"
python3 -B tools/build.py --in2010 --wdk "$WDK" --pcw "$PWD/build/pcw" --strict
sh profiles/kona/test.sh
sh tools/test.sh op8dxv
sh tools/test.sh op8venus
```

工具在 `build/in2010` 输出文件，逐一比对 [未签名的 SHA-256](../../tools/build.py)。参考环境为 Apple clang 21.0.0、lld-link 23.1.5，GPIO 用 lld-link 19.1.7，版本资源使用 llvm-rc 和 llvm-cvtres。`--strict` 会在任何一项哈希不符时返回失败。其他工具链可以省略此选项，构建结果仍会逐项标出差异。仅构建个别组件时在命令尾追加组件名，例如 `op8pep op8kgpio`。只有构建 op8venus 才需要 `--pcw`。

## 配置配对

- [UEFI 与按键](../../firmware/acpi/in2010/README.md) 需要对应的板级 AML、时钟接口和平台工程。交接表应包含 MC0、SH0、MM2、MM3 和 ACV 五项。完整启动镜像还要保留原来的启动菜单。只部署驱动不会提供这些固件资源。
- 针对已配置的 IN2010，参考配置在 op8pep 的 Parameters 中使用 `RpmhVote=1`、`SmmuVotes=1`、`FabricVotes=1`、`DynamicBcm=1`、`NativeGpu=1`、`EmbeddedGovernor=1`、`BootEnvelope=1` 和 `VideoRate=444`。独立 op8gov 停用。444 MHz 是视频引擎的请求频率，Adreno 3D 使用独立的频率域。请勿在资源交接不匹配的设备套用这些值。
- [视频安装条件](../../drivers/video/README.md#安装) 包括将 VIDEO 从 qcdx 的资源中分离。参考机沿用 R23 显示驱动和 `EnableIndependentFlip=0`。构建工具不提供 R23 的高通二进制，也不更改 Windows 设置。服务名仍为 `op8vdec`。PCW 清单中的 `applicationIdentity` 沿用原计数器资源模块名，安装时要确认资源路径与实际文件匹配。`OP8 Venus` 计数器按成功返回的图像计数，不能当作屏幕呈现帧数或任务管理器的 GPU 百分比。
- 在替换日用配置前保留匹配的旧固件、旧显示绑定和旧服务设置。先临时启动，核对 PEP、原生按键、Adreno 和两路 SMMU 的设备状态，再验证 3D、播放、按键与普通重启。

## 真机记录的适用范围

Chrome 串流测试使用同一对视频组件及较早的温控策略。3840×2160 VP9 60 fps 片源播放 31.028 秒，浏览器报告丢弃 72/1832 帧（3.93%）。活动期间六次采样均为 444 MHz，结束后回到 240 MHz。解码器未报告失败。该结果没有覆盖所有网站、浏览器或长时间负载。下面的 CPU 成绩来自更新后的分域温控配置，尚未用这套温控重新测量完整串流。

## 分域温控与调频

这个版本在 OnePlus 8 IN2010 上由同一支 `op8pep.sys` 接收 Windows PPM 请求、读取片上温度并向三个 EPSS 调频域提交请求。基础版 [op8pep](../../drivers/power/op8pep) 和 [独立 op8gov](../../drivers/power/op8gov) 仍保留，方便复现之前的环境。

**状态**　Windows ARM64 完成过一次 RAM 启动、一次完整 CPU 测试。三个调频域工作正常。普通开机、长期温控与休眠恢复需要在目标配置下分别验证。

**安装**　[INF 模板](op8pep/package/op8pep.inf) 保留基本接口，版本为 1.3.1.0。此模板没有启用硬件接管。设备为 `ACPI\QCOM2519`。不要在同一设备上同时运行两个 PEP，或让独立调频服务和内置调频器同时写 EPSS。切换前需要匹配的 UEFI、已签名的驱动和可独立恢复的旧配置。不要在运行中的系统卸载存储或显示时钟的提供者。

**构建**　在仓库根目录执行。需要 Apple Clang 21 或兼容的 AArch64 Windows 交叉编译器、LLVM 资源工具、支持 ARM64 的 lld-link 和 WDK 10.0.26100.0（KMDF 1.15）。生成文件未经签名。

```sh
mkdir -p build/kona
WDK="/path/to/Windows Kits/10" OP8_PEP_OUTPUT="$PWD/build/kona/op8pep.sys" \
    sh profiles/kona/op8pep/build.sh
sh profiles/kona/test.sh
```

## 温度与控制权

| 感测器 | 影响范围 | 软限幅 | 恢复 | 立即保护 |
|---|---|---:|---:|---:|
| TSENS0 通道 1–4 | CPU 0–3 | 75°C | 低于 70°C | 80°C |
| TSENS0 通道 7–12 | CPU 4–6 和 CPU 7 | 75°C | 低于 70°C | 80°C |
| TSENS0 通道 13–14 | CPU 7 | 75°C | 低于 70°C | 80°C |
| 其余有效通道，包括共享区域 | 全部三域 | 70°C | 低于 65°C | 75°C |

[温度策略](op8gov/ThermalZones.inc) 与 [快速升频](op8gov/PpmRise.inc) 共享 EPSS 所有权。各域有独立的步进时间，持续过热至最低档、感测器失效等情形会扩大限制范围。出现保护事件后由全局逻辑控制恢复。以上是 Windows 的配置值，不能用于判断外壳或电池安全温度。

传感器分组参考一加公开的 [19821 热区](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8250/blob/01fb3921e0f57c338c95f9bcbe1a9938821c7e6d/vendor/qcom/proprietary/devicetree-4.19/19821/kona-thermal.dtsi#L863-L1126)、[频率域映射](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8250/blob/01fb3921e0f57c338c95f9bcbe1a9938821c7e6d/vendor/qcom/proprietary/devicetree-4.19/19821/kona-thermal-overlay.dtsi#L130-L305) 和 [CPU7 通知机制](https://github.com/OnePlusOSS/android_kernel_oneplus_sm8250/blob/1d2678a3548f4825447f17b25a5cc1754c4cd1ae/drivers/cpufreq/qcom-cpufreq-hw.c#L703-L742)。Android 的特殊 LUT 选择、85°C 第二层冷却和用户空间策略没有整体移入 Windows。

## 验证记录

[较早的统一限频配置](https://browser.geekbench.com/v7/cpu/1196074) 的 Geekbench 7.1.2 单核为 842，多核为 2467。[本配置](https://browser.geekbench.com/v7/cpu/1196492) 单核为 843，多核为 2703。三域同时限幅的多核样本从 115/128 降至 88/124，最高 60 秒均温从 67.72°C 增至 71.75°C。两组各跑一次，登录期间的背景工作量不同，无法单独量化每一处修改的作用。

构建参考值以未签名的 PE 为准，SHA-256 为 `f80d5fd7d96f8697b8bfd51fb6b48bf406eef79d10525f3f16bc87bcea272020`。机器上的证书、日志和已签名程序不随仓库分发。
