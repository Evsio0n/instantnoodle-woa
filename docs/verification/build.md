# 源码候选版验证

记录日期为 2026-12-02。使用项目现有 WDK 26100 头文件、库与 Clang/LLD 交叉工具链验证目标架构。源码整理时重写了部分描述符、构建文件、验证器和板级接口。开发机历史结果见[硬件表](../hardware.md)。

| 发布组件 | 此次实际检查 | 验证边界 |
| --- | --- | --- |
| EDK II SY771 库、PCI0/触摸 SSDT 和 MCFG | 固定 Mu 头文件下生成 AArch64 COFF 及库；iasl 编译与 acpiexec 求值；MCFG 长度及校验和验证 | 独立组件，仍需整机固件集成 |
| GPU0、PEP/双 SMMU | 两张 AML 模板与实际启动镜像中的 37,678 / 20,850 字节相符；iASL 20230628 和 acpiexec 验证了 GPU 方法、PEP STND/PPPM/PPRR (12/34/33) 与 MMU UID (0/1) | 模板仍需本机固件的板型核验、字段填充和发布；详见 [ACPI 清单](../../firmware/acpi/README.md) |
| 电池 ACPI | iasl 20230628 编译，0 错误、0 警告；检查十个占位符，编译三个 AArch64 COFF 对象并归档 | 板级 SPMI 读取适配器为本次整理；此版本待硬件回归 |
| Op8Bt、Sy771、op8sens、op8haptic、op8amp | 五个驱动在临时目录实际编译并链接为 AA64 Windows 原生映像 | 尚未在原生 Windows VS/MSBuild 下逐个重建或将这些发布版重新签名上机 |
| 双向音频更新 | op8audio、op8adsp、Op8AudioDma 与更新的 op8amp 均交叉编译并链接为 ARM64 原生驱动；requester 的 ASL 通过 iASL，并经 acpiexec 验证缺省隐藏和模拟启用 | [开发版录放证据](audio.md)；公开版改用同步缓冲交接和真实 requester 的逻辑 DMA 地址，整套仍需板级回归 |
| 音频宿主机检查 | 校验器按帧复核真实 6 秒录音；合成用例覆盖声道、文件截断、恒值与变信号。数字限幅器另通过静音、左右声道隔离、满幅和增益用例，满幅输入峰值为 23197 | 无需手机运行；数字限幅测试不能测量功放温度、音圈位移或真实声压 |
| op8sens 的 HID 描述 | 四种输入和四种功能报告的尺寸、集合嵌套通过静态检查 | 新生成的描述符待真机枚举与功能回归 |
| 输入相关 ACPI | 触摸、蓝牙传输和按键表通过 iasl 编译；按键示例需正确板级资源 | 构建结果与板级所有者/唤醒路由分开验收 |
| 用户态按键与 D3D11 验证工具 | 编译为 Windows ARM64 COFF | 发布版 HLSL 与精简按键工具还需 Windows SDK 环境链接及实机运行 |
| 运动 SEE 客户端 | 在固定上游头文件上构建并执行宿主机订阅与短输入检查 | 宿主机测试不启动 DSP |

发布树为纯文本源码和文档。正式签名、设备固件、完整系统安装与启动镜像不属于本次验证。

# 日用驱动的重建比对

记录日期为 2026-12-17。用 [`tools/build.py`](../../tools/build.py) 从本仓库的源码编译日用系统的驱动，再与手机上正在使用的文件比较。比较前去掉签名、校验和与链接时间，其余逐字节比对。

工具：Apple clang 21.0.0、LLD 18.1.3（op8dxv 用 LLD 23.1.5）、WDK 10.0.26100。

| 项目 | 结果 |
| --- | --- |
| op8adsp、op8slpi、op8qrtr、op8pil、op8dpp、op8usb、op8wd、op8gov、op8venus、op8dxv、op8sens、op8audio、Op8Bt、Sy771、PonWake、op8charge、op8dpport、Op8PepPass、Op8SmmuTrace | 19 支全部相同 |
| op8pd | 可以编译；手机上是较早的版本，没有比对 |
| op8pep | 提交 `72d5b3c` 的源码由它自己的 `build.sh` 重建，相同；之后的整理版逐个函数比对，还没有在手机上运行（见 [op8pep](../../drivers/power/op8pep/README.md#与手机上版本的关系)） |
| 高通 D3D11、D3D12、SMMU 驱动的修改 | `apply_daily.py` 由原厂文件生成的结果与日用文件签名前相同 |
| op8venus 的会话模拟 | 全部通过（ASan、UBSan） |
| op8dxv 的三个主机测试 | 全部通过 |
| SEE 客户端检查 | 通过 |
| Op8Pkg 的视频路由 | 开、关两种设置都能编译并连结；没有用公开目录重新制作启动镜像 |

没有检查的部分：各目录的 Visual Studio 工程没有用新源码重新编译。

# 2026-12-26：补齐日用系统

记录日期为 2026-12-26。工具同上；数据机的固件驱动用 clang 18.1.3 与 iasl 20230628。

| 项目 | 结果 |
| --- | --- |
| op8dp | 与手机上的文件相同 |
| PonWake（含音量键） | 代码与手机上的文件相同，只有传给 KMDF 的源码行号不同 |
| op8slpi、op8qrtr、op8pil、op8dpp、op8usb、op8wd、op8gov、op8audio、Op8Bt、Sy771、op8charge、op8dpport、Op8PepPass、Op8SmmuTrace | 与 `build.py` 记录的版本相同 |
| 之后统一函数名、拆分头文件、重新排版和整理注释（驱动与 Op8ModemDxe、Op8WifiLink） | 把 `__LINE__` 固定为同一个值，前后各编译一次：除了下面修正过的 op8mdm，驱动与 UEFI 部分全部相同 |
| 之后换成现在的目录和文件名 | 用同样的方法比较：23 支驱动与 4 个 UEFI 输出全部相同；`build.py` 有记录的版本仍与记录相同 |
| Op8ModemDxe（`op8modem.ffs`） | 与开发机日用镜像里的文件逐字节相同 |
| op8mdm | 整理后加上三份不公开的清单，与手机上的文件相同。之后又修正了三处小问题（见 [op8mdm](../../drivers/modem/op8mdm/README.md#构建与测试)），现在的版本可以编译，**没有在手机上运行** |
| op8mdm 的损坏数据测试 | 用模拟的数据机送出随机损坏的回应，在 AddressSanitizer 与 UndefinedBehaviorSanitizer 下运行。找到上面的短信问题和移位问题，修正后 3,720 轮没有再发现问题。测试程序不在本仓库 |
| op8adsp、op8sens、op8venus、op8dxv、op8pep | 新功能补进了整理版，可以编译，**这样编出的文件没有在手机上运行** |
| op8mdm 的 12 个主机测试 | 全部通过；其中 3 个需要手机自己的 `modem_a` 副本 |
| op8venus 的会话模拟；op8dxv、op8dp、op8pep、PonWake 的主机测试 | 全部通过 |
| Op8El2Dxe 的 USB 与数据机路由 | 开、关两种设置都能编译；没有用公开目录重新制作启动镜像 |
| Wi-Fi 连接（Op8WifiLink）搭配公开的 SSDT | 可以编译，没有在手机上运行 |
| [apps](../../apps/README.md) | 程序源码与日用版相同；编译与安装脚本改了文件夹位置，改后没有运行过 |
