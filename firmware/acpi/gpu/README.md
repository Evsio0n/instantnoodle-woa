# GPU0 的 ACPI 表

生成 Windows 显卡设备 GPU0 的 SSDT：引擎、电源档位、资源和屏幕描述。

- **状态**：用下面的输入生成的表，与开发固件里的模板哈希相同。
- **使用**：把生成的表并入固件。输出含有你自己提供的外部内容，请放在私人的构建目录，**不要公开**。
- **构建**：`generate_gpu0.py`，再用 `check_gpu0.py` 检查。

## 输入

| 输入 | 版本与哈希 |
| --- | --- |
| Kona MTP 参考 ASL | [8250/src/DSDT_8250_MTP.dsl，提交 7bbefed](https://github.com/WOA-Project/acpi_oem_qcom_common/blob/7bbefedc484d5c9e3296e4b47bd145cc45c18bcd/8250/src/DSDT_8250_MTP.dsl)。原始文件 SHA-256 `7f1fa976438265a7f1cfac7a896f157a48ede0d0a39eb81a89ef54f9a39262af`，换行符要保持原样 |
| IN2010 屏幕描述 | 三星 ANA6705 的 XML，带有开发时的 Windows EDID 和实际尺寸。加上一个结尾 NUL 后的 SHA-256 为 `4f0e93a8690fe96e5971575501d436a554b31378e04d17c001dd064de82f0b19`。请自行准备有权使用的文件；原厂 XBL 里的描述可能缺少 Windows 需要的字段 |
| 工具 | Python 3.9 以上，ACPICA 的 iASL 和 acpiexec。要得到相同的哈希，用 ACPICA 20230628；编译器版本会写进表头，也可能改变编码 |

## 生成与检查

在本目录运行，输出目录要是新的，并且在仓库之外：

```sh
python3 generate_gpu0.py --dsdt /path/to/DSDT_8250_MTP.dsl \
    --panel /path/to/OP8PanelAna6705.xml --out /path/to/private-build/gpu0
python3 check_gpu0.py /path/to/private-build/gpu0/GpuPnp-0d10.aml
```

生成器读取参考 ASL，保留 PMCL 选择值和 P007，把 P004 换成四个使用中的档位加上关闭，从 `ENGS` 去掉 `VIDEO` 并调整长度。`_CRS` 与 `RESI` 的 14 项按位置一一对应，两段 PDC 按 Windows 资源标签的顺序排列。表还提供 `TMDT`、`REGR`，以及 `GPU0._ROM` 里的屏幕描述。脚本里只有板级数据和自写的转换；OEM 方法和屏幕内容在生成时才放进去。

## 哈希

| 文件 | 字节 | SHA-256 |
| --- | ---: | --- |
| `GpuPnp.aml`，带版本标记的模板 | 37,678 | `b6f1abd5c405736cc64061110b2788883601b5d2a244844dedce7840b0f92a44` |
| `GpuPnp-0d10.aml`，填入版本并重算校验和 | 37,678 | `3f5f519515b506a0c2fe29065eb4d3894f7705d160c3567ba8c33378d712b19e` |

第一个哈希与开发时的记录相同。第二个是按固件的填写步骤在电脑上重现的运行时形式；正式固件要用平台接口确认手机和 GPU 的版本。两个文件的 ACPI 校验和都正确。

ACPICA 没有报错，只对 `_ROM` 的第三个参数给出一条警告：驱动的约定多一个屏幕编号，标准方法只有两个参数。这里保留开发时的 `_ROM`，以便逐字节重现；新的整合可以改用[独立的屏幕描述生成器](../../../drivers/display/qcdx/panel-rom.md)，它明确处理空读取，但表的哈希会不同。

检查时提供 SOID 0x164、SIDV 0x20001 和 SIDT 0，平时由平台 DSDT 给出。十次 `acpiexec` 求值覆盖：`_HRV`、四个引擎、PMCL 的 15 个顶层元素和 12 个组件、五个核心档位和 11 个带宽档位、五组 RPMh 数值（256/192/128/64/0，两个 ACD 字都是 0）、被限制在 4096 字节的读取，以及超出结尾时的 NUL。

## 范围

固件确认机型后只发布一个 GPU0 设备，准备好供电与时钟，并提供对应的 SMMU、PEP 和微码加载。Windows 的显卡驱动和平台 DSDT 是另外的输入。这里只证明 ACPI 模板逐字节相同，不代表完整固件、已安装的驱动或新的 3D 测试。视频解码、HDR 和亮度校准另有标准。

## 亮度：GPU0.BLCP

[blcp.aslinc](blcp.aslinc) 是 GPU0 设备里的可选方法。屏幕描述选择 DSI 背光控制（BacklightType 3），这时显示驱动通过 `GPU0.BLCP(level × 65535, millinits)` 向 ACPI 要亮度命令。没有这个方法时，它发送一字节的 DCS 51；而 ANA6705 用两个字节（高位在前）读取 11 位的 DBV，所以拖动 Windows 的亮度条时，每隔几个百分点就会亮、暗、再亮。BLCP 返回一条 DCS 长写入 `39 51 hi lo`，DBV = 16 + Arg0 × 2031 / 65535，范围 0x010 到 0x7FF，不会是 0，也不会进入 HBM。

使用时，在生成的 ASL 里 GPU0 设备的 `_ROM` 之后加上 `Include ("blcp.aslinc")`，再照常编译。上面固定哈希的模板不变，加入 BLCP 的表有自己的哈希。ACPICA 20230628 没有新的警告；`acpiexec` 对 Arg0 为 0、0x7FFF、0xFFFF 分别得到 `39 51 00 10`、`39 51 04 07`、`39 51 07 FF`。

在开发机上，亮度 50% 时驱动的 DSI 命令缓冲区里是 `39 51 04 07`，51% 时是 `39 51 04 1B`，不再有一字节的 `15 51`；亮度条从 0 到 100 单调变亮。
