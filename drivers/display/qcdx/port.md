# IN2010 Adreno 650: Qualcomm driver changes and hardware evidence

## 实测驱动从哪里来

开发机图形栈使用 Qualcomm 的闭源 KMD/UMD、板级绑定、电源与 SMMU 交接、GPU 固件加载和面板配置。公开的 [WOA Kona DXKM 固定提交](https://github.com/WOA-Project/windows_silicon_qcom_kona/tree/22221a09e02cb7054792427af60299b1c34d3c3e/Drivers/Graphics/DXKM) 提供原包。本地累计 KMD 构建清单记录了 **116 个位置的修改**，其中有些是同一改动的多条机器指令。构建清单本身不足以证明每一条都被运行或都必需。

| 对照物 | SHA-256 / 辨识依据 |
| --- | --- |
| 固定原包 qcdxkm8250.sys | `ff4846e4533708e4efd3a18971eefcd2ea438b10d31f266d569c65d9eae70ed5` |
| 显示修复前的实验 KMD | `d08cd5fa5edbd1e9821d784b84fcbf647e8656580f451f2170059cbf81a7c32f` |
| 第 1254 轮采用的显示修订 | `df4d55fbd29272e03caab74146517f781f67e9af3aeba79ceef8c6e6accfe178` |
| 后续 DriverStore 回读的 KMD | `bf1c8964dc6ba76de55b0dfb933387e341fd94937085b6f57b190169ae3ad31b`。与上一行的原始 .text 区段 SHA-256 相同；整文件不同。 |

板级显示适配器是 ACPI QCOM253A、修订 0D10；驱动版本记录为 27.20.2140.0。保存的桌面注册项为 D3D11 指向 `qcdx11arm64xum8250.dll`。原包同时含有名称相近的 `qcdx11arm64um8250.dll`。可用仓库内的 [63 文件原包清单](kona-dxkm-manifest.json) 核对来源。现有像素测试日志未保存同一进程已加载的 UMD 哈希，单凭文件名或驻盘哈希不能判定运行中的 DLL 有二进制修改。

## 哪些图形部分做过适配

- **UEFI / ACPI**：本机 GPU0 的资源映射、硬件修订号、热域/电源档位、ENGS 引擎与 MMU 描述；GPU CX 和时钟交接；内置面板 XML 通过 GPU0 的 _ROM 路径提供。开发配置使用独立的显示和图形 SMMU 资源，并关闭 VIDEO 引擎。
- **KMD 与 GPU 启动**：工作组合还涉及 GPU 识别、PDC/GMU 资源与启动、命令处理器初始化、KMD 与平台电源/固件加载提供者之间的配合。实验累计修改和外部固件是完整开发机配置的一部分；下面的显示补丁单独应用于原包时，其他这些部分依然缺失。
- **显示输出**：MDP 能力表、DSI 7 nm PHY 选择、DSC 命令包、KMD 向用户态报告的压缩布局，以及显示控制器第一次初始化和后续重新初始化时的 UBWC 设置。[显示侧 19 条记录](display-records.json) 来自累计清单，已按 PE 节区逐条核对原始和最终 KMD 的值。19 条中含下文能单独验证的 4 条；其余是移植记录，未逐条做消融试验。

## 花屏修复的真机对照

D3D11 离屏像素正确时，屏幕仍曾出现条纹。三轮对照均使用同一代观察配置。

| 轮次 | 显示管线的实际行为 | 结果 |
| --- | --- | --- |
| 1246 | 只改共用 UBWC 设置函数，活动路径依旧写入 UBWC_STATIC = 0x1030 | DMA3 解压错误重复出现，用户看到条纹 |
| 1250 | 初始读到 0x103e，约 20 ms 后显示重初始化又写回 0x1030 | 条纹复现 |
| 1254 | 初始和重初始化都走同一板级设置，UBWC_STATIC = 0x103e、UBWC_CTRL_2 = 2 | 67 个统计窗口、累计 4,288 次采样，DMA3 UBWC 错误为 0；机主确认画面干净 |

该干净轮次仍使用 DSC MIN_QP 12。第 1289 轮的运行笔记另记录了移除 IntrTrace 过滤器后的桌面与 D3D11 验收。硬件绘制程序得到 2048 个绘制色、2048 个清屏色、其他像素 0；它与面板扫描输出是两项独立测试。

## 复核与生成显示子集

使用自行取得的面板描述时，可用 [GPU0._ROM 生成器与 ACPI 边界测试](panel-rom.md) 生成 ASL。面板配置与 KMD 显示补丁是两项独立的构建输入。

仓库只提供原创建材、校验值和补丁信息。请自己准备获准使用的 Qualcomm 文件。从仓库根目录执行：

```sh
python3 drivers/display/qcdx/verify_kona_dxkm.py /path/to/Drivers/Graphics/DXKM
python3 drivers/display/qcdx/apply_mdss.py /path/to/qcdxkm8250.sys
python3 drivers/display/qcdx/apply_mdss.py /path/to/qcdxkm8250.sys --output ./qcdx-mdss-unsigned.sys
```

第二行执行内存校验；第三行只创建新文件。脚本要求精确匹配原包或显示修复前实验 KMD 的 SHA-256，再校验四个显示位置的旧指令和输出 .text 哈希。生成物按标准 PE 格式去掉已失效的证书表，更新校验和，属未签名的本地构建材料。发布时需走适用的驱动签名和安装流程。

对修复前实验文件执行后，.text 与第 1254 轮的现存 KMD **逐字节相同**。对未修改原包执行后只增加四条显示修改，不能复现那轮完整驱动。仓库中不含 Qualcomm SYS/DLL、设备提取的面板 XML、私钥或完整实验驱动包。

## 日用系统的修改

上面是内核驱动显示部分的记录。日用系统另外修改了三个文件，完整的修改清单在 [daily-patches.json](daily-patches.json)，每一处都写了用途。

| 文件 | 修改 | 解决的问题 | 测试结果 |
| --- | --- | --- | --- |
| `qcdx11arm64xum8250.dll` | 72 个字 | 高通用户态驱动把 GPU 当成 A690（8 个 CCU）。改成 A650 的值：bin 宽对齐 96、高 16，以及 CCU、`PC_POWER_CNTL`、`RB_DBG_ECO_CNTL` | TDR（0x141）由 12 轮 8 次降到 37 轮 2 次 |
| 同上 | 其中 24 个字 | 不再公布 VP8、VP9 的硬解 profile，避免 YouTube 绿屏。VP9 现在由 [op8venus](../../video/) 提供 | 绿屏消失 |
| `qcdx12arm64xum8250.dll` | 4 个字 | D3D12 的 bin 对齐，同样改成 A650 的值 | 虚拟机窗口卡顿时的 TDR 由 8 轮 8 次降到 0 次 |
| `qcsmmu8250.sys` | 2 个字 | 一处改掉错误的芯片编号读取；另一处保留 GPU context bank 的 `HUPCF`。清掉它时，一次 SMMU 故障会让命令处理器读到全零，接着引发 TDR | 9 轮 0 次 TDR |

用自己取得的原厂文件生成：

```sh
python3 drivers/display/qcdx/apply_daily.py /path/to/qcsmmu8250.sys
python3 drivers/display/qcdx/apply_daily.py /path/to/qcsmmu8250.sys --output ./qcsmmu8250-unsigned.sys
```

脚本核对原文件的 SHA-256、每一处的旧值，以及结果的 SHA-256。结果与日用文件签名前逐字节相同。

没有整理成清单的部分：
- 日用的内核驱动 `qcdxkm8250.sys` 还有其他修改，这里只公开显示部分。
- 日用系统的 GPU 命令处理器微码是 linux-firmware 的 `a650_sqe.fw`，不是高通包里的旧版。换用后 TDR 没有变化。

仍未解决：偶尔还有一种 TDR（命令处理器收到非法指令），原因未明。
