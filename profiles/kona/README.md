# Kona 电源管理配置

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
