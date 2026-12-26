# PEP0 与两个 SMMU 的 ACPI 表

生成固件里的 OP8GMU1 表。虽然表名里只有 GMU，它同时包含 PEP0、MMU0 和 MMU1。

- **状态**：生成的模板与开发固件里的相同。
- **使用**：安装前要由固件填入一个地址，见[填入地址](#填入地址)。[单独的 SMMU 表](../smmu/)是它的一个输入，**不要两张一起安装**，否则设备会重复。
- **构建**：`generate_pep.py`

## 生成

需要 Python 3 和 ACPICA iASL 20230628，以及[指定提交的 Kona MTP DSDT](https://github.com/WOA-Project/acpi_oem_qcom_common/blob/7bbefedc484d5c9e3296e4b47bd145cc45c18bcd/8250/src/DSDT_8250_MTP.dsl)。脚本先核对它的 SHA-256，再在本机取出资源、拓扑、INTR 和稳压器的声明，与 IN2010 的修改合并。每次使用新的输出目录：

```sh
python3 firmware/acpi/pep/generate_pep.py /path/to/DSDT_8250_MTP.dsl build/pep
```

板级部分选用 34 个 HLOS 稳压器名称，保留参考文件的范围描述，并修改 IRQ 的触发方式。`STND` 列出 12 个 GPU 供电方法。显卡组件描述 CX 供电开关和板上的时钟，包括 200 MHz 的 GMU 时钟，其余组件保留所需的状态结构。拓扑参考了 [pipa 平台的供电描述](https://github.com/Project-Silicium/Silicium-ACPI)。生成器里的板级部分按本仓库的许可；你提供的参考文件和生成的表仍受上游条款约束。

[Op8Tree.asl](Op8Tree.asl) 是 [op8pep](../../../drivers/power/op8pep/README.md#安装与回退) 需要的另一张表。

## 哈希

开发固件里的模板为 **20,850 字节**，SHA-256 `0b27eda3c71f31122640465e89b4305c1f8ee122d716764de4e452148740ebe0`。默认情况下，哈希和校验和都正确才会输出 `PepSmmu.template.aml`；同时导出一份 ASL 供查看。iASL 版本不同时，用 `--source-only`，再自行比较 AML。这个哈希是填入地址**之前**的模板。

## 填入地址

`PRLG` 是开发固件记录启动进度用的 OperationRegion。模板里它的 64 位地址是占位值 `0x5045505452414345`。安装之前，固件取得这次启动预留的标记内存，把 PRLG 指到标记基地址 + 0xe00，确认恰好替换一处，再重算 ACPI 表头的第 9 字节。这 0x30 字节必须有效、可写，在交接期间一直保留，并归这个平台所有。**不要把没有填好地址的模板装进系统。**

正式的整合可以整个去掉这段记录和对它的调用，得到的就是另一张表。基础 DSDT 要提供 `PSUB` 和 `SVMJ`；平台还要提供供电、时钟、GIC 路由、IORT 和对应的 Windows 驱动。
