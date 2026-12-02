# IN2010 SMMU ACPI device definitions

The two ASL includes describe the applications SMMU and graphics SMMU presented to qcsmmu8250 on this board. They are project-authored declarations of the measured namespace and board resources. The standalone SSDT is a compilation and integration fixture. The desktop firmware already defines both devices in its combined PEP/SMMU SSDT; firmware should publish each device once. For the combined build, include each fragment in the system-bus scope of the table that owns the corresponding device.

| Device | IDs | Memory | Interrupts (GSIV, level/high/exclusive) |
|---|---|---|---|
| MMU0 | QCOM2509, UID 0 | 0x15000000, length 0x100000 | 129–150, 213–224 and 347–369 (57 descriptors) |
| MMU1 | QCOM2509, CID OPN0F51, UID 1 | 0x03DA0000, length 0x10000 | 710–717 (8 descriptors) |

Both devices return the platform PSUB and SVMJ values and depend on PEP0. The MMU1 compatible ID is retained for namespace compatibility with the captured build. These objects describe PnP resources. Power/clock management, IORT stream topology and Windows context-bank configuration are separate inputs.

## Build and compare

From this directory, with Python 3 and ACPICA iasl:

```sh
mkdir -p build
iasl -p build/Smmu -tc Smmu.asl
python3 verify.py build/Smmu.aml
```

With iasl 20230628 this compiles with zero errors and warnings. The standalone table is 908 bytes, SHA-256 `d4a0a0aa5a71d8926ec7eb7887989553887573a304251169e60c72d835471597`. The verifier checks the ACPI checksum and each complete, length-delimited DeviceOp. It can also check a locally held copy of the original combined SSDT.

| DeviceOp | Bytes | SHA-256 |
|---|---:|---|
| MMU0 | 625 | 3e90c3a85ebe1bbc6a14356289caf305b247a02c0d80defbd46441abf296f272 |
| MMU1 | 197 | 0fb037632d624eb86e34c3b302f713747294694fdaba4a01fe3057ad39d5f6d7 |

Both hashes were reproduced from the source above and compared with OP8GMU1 in the locally retained desktop firmware (round 1389 boot receipt, image SHA-256 `1f9f085ead071912fea0794a4524a9fe20d833b3783674dd6fd1b65e59575b34`). Its embedded 20,850-byte combined template has SHA-256 `0b27eda3c71f31122640465e89b4305c1f8ee122d716764de4e452148740ebe0`. The previous Windows snapshot recorded QCOM2509 UID 0 and UID 1 with service qcsmmu, Started, problem 0. This establishes the historical binding; the standalone fixture has been tested offline.
