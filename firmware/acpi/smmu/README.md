# 两个 SMMU 的 ACPI 设备

两段 ASL 描述交给 qcsmmu8250 的应用处理器 SMMU 和显卡 SMMU。

- **状态**：开发固件使用同样的定义，但放在[合并的 PEP/SMMU 表](../pep/)里。单独的 `Smmu.asl` 只用来编译和比较。
- **使用**：把两段 ASL 分别包含到拥有该设备的表的系统总线范围里，每个设备只发布一次。
- **构建**：`iasl`，见下文。

| 设备 | ID | 内存 | 中断（GSIV，电平/高/独占） |
| --- | --- | --- | --- |
| MMU0 | QCOM2509，UID 0 | 0x15000000，长度 0x100000 | 129–150、213–224、347–369（57 项） |
| MMU1 | QCOM2509，CID OPN0F51，UID 1 | 0x03DA0000，长度 0x10000 | 710–717（8 项） |

两个设备都返回平台的 `PSUB` 和 `SVMJ`，并依赖 PEP0。MMU1 保留兼容 ID，以便与开发固件的命名一致。这里只有 PnP 资源；供电与时钟、IORT 的流拓扑和 Windows 的 context bank 设置是另外的输入。

## 编译与比较

在本目录运行，需要 Python 3 和 ACPICA iasl：

```sh
mkdir -p build
iasl -p build/Smmu -tc Smmu.asl
python3 verify.py build/Smmu.aml
```

iasl 20230628 编译没有错误和警告。单独的表为 908 字节，SHA-256 `d4a0a0aa5a71d8926ec7eb7887989553887573a304251169e60c72d835471597`。`verify.py` 检查 ACPI 校验和，以及两个完整的 DeviceOp；也可以拿它检查自己保存的合并表。

| DeviceOp | 字节 | SHA-256 |
| --- | ---: | --- |
| MMU0 | 625 | `3e90c3a85ebe1bbc6a14356289caf305b247a02c0d80defbd46441abf296f272` |
| MMU1 | 197 | `0fb037632d624eb86e34c3b302f713747294694fdaba4a01fe3057ad39d5f6d7` |

两个哈希都由上面的源码重现，并与开发固件里的合并表比较过，结果相同。Windows 里 UID 0 和 UID 1 两个 QCOM2509 都由 qcsmmu 启动，问题代码为 0。单独的表只做过离线测试。
