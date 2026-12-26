# op8pil：GPU 与视频固件的加载

op8pil 提供 PIL（Peripheral Image Loader）设备接口，只加载 GPU 的 zap shader 和 Venus 视频固件，两者都由 TrustZone 验证。视频解码由 [op8venus](../../video/op8venus/) 负责。

- **状态**：日用系统在用。本目录编出的文件在手机上试过。
- **安装**：根设备 `ROOT\OP8PIL`，随系统启动（1）。要设置 `Pas09Region`，并准备本机的视频固件。
- **构建**：`python3 tools/build.py --wdk "/path/to/Windows Kits/10" op8pil`

## 服务与固件

服务名为 `op8pil`，使用 `legacy` 构建配置，`Start=1`（系统启动）。根设备为 `ROOT\OP8PIL\0000`。驱动只接受内核在 `PASSIVE_LEVEL` 发出的加载、验证和卸载请求。

| 用途 | 镜像来源 | 服务 `Parameters` 下的 DWORD |
| --- | --- | --- |
| GPU（PAS 13） | 按 qcdx 提交的路径读取 | `Pas13Region=0x8E21A000`，缺省或为 0 时使用同一地址，预留 8 KiB |
| Venus（PAS 9） | 只接受文件名 `op8vd-venus.mbn`，实际读取 `\SystemRoot\System32\drivers\op8venus\venus-in2010.mbn` | 必须设置 `Pas09Region=0x8E800000`，预留 5 MiB |

这两个地址由安装环境设置，驱动只读取并校验。请使用本机的原厂视频固件。视频固定交给 op8venus，驱动不读取 `VenusNative`，也不接受 qcdx 的 `qcvss8280.mbn` 请求。

## 加载与关闭

[`op8pil.c`](src/op8pil.c) 从单个 ELF 文件读取头部、哈希段和程序段。LOAD 向 TrustZone 提交元数据，设置预留区域并复制程序段。AUTH 在同一文件句柄上请求 PAS 验证。

- GPU 断电时，UNLOAD 保留已验证的 zap shader，后续可以复用。
- Venus 由加载它的句柄独占。正常使用时先发送 UNLOAD，再关闭句柄。若直接关闭，驱动会释放尚未验证的镜像元数据，或对已验证的固件执行与 UNLOAD 相同的关停流程。若 PAS 关停失败，驱动保留占用，防止其他句柄覆盖仍可能运行的固件。

## EL2 下的视频核心

[`venus_el2.c`](src/venus_el2.c) 通过 [`venus_el2.h`](src/venus_el2.h) 与加载流程衔接。只有 ACPI 表 `QHE2` 指明系统运行在 EL2，驱动才会操作视频核心的复位寄存器。UEFI 须先为固件的 SMMU 流 `0x2102` 建立路由，见 [Op8Pkg](../../../firmware/Op8Pkg/README.md) 的 `QHEE_EL2_VENUS_FW`。驱动只检查路由。

PAS 9 验证通过后，驱动检查路由、固件地址窗口和复位状态，启动或加入 APSS 看门狗，再写入窗口和安全流 ID 寄存器并解除复位。PAS 关闭成功后，驱动将自己启动的核心重新置于复位状态。再次启动前，驱动先结束上一次的看门狗线程。

在 EL2 下，Venus 的 AUTH 还要求核心从复位状态启动，且读回的复位位已清零。启动失败时，驱动尝试关停 PAS 9，并将启动错误返回给调用方。可在 `\SystemRoot\op8pil.log` 中查看 `pil-txn` 的返回状态、`venus-el2-start` 的复位寄存器读回值和 `venus-el2-fault` 的 SMMU 故障记录。PIL 也向 UEFI 的 OP8H 标记区写入事件。

看门狗的启动日志为 `C:\op8\op8pil-venus.log`，每 5 秒的状态记录写入 `C:\op8\op8pil-wd.log`。线程最多运行 12 分钟，只有启动看门狗的驱动会关闭它。
