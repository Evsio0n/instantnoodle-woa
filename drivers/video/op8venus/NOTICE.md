# 来源与许可

本目录的代码按 **GPL-2.0-only** 发布（全文见 [LICENSES/GPL-2.0-only.txt](../../../LICENSES/GPL-2.0-only.txt)）。与 op8dxv 共用的 `drivers/common/venus_ioctl.h` 是 MIT。

| 文件 | 来源 |
| --- | --- |
| `bufsize.[ch]` | 缓冲大小的计算改写自 Linux 7.3.1 的 `drivers/media/platform/qcom/venus/hfi_plat_bufs_v6.c` 和 `helpers.c` |
| `hfi_pkt.[ch]`、`hfi_queue.[ch]` | HFI 封包与队列的布局对照 Linux 同目录的 `hfi_cmds.h`、`hfi_helper.h`、`hfi_msgs.h`、`hfi_venus.c` |
| `hfi.c`、`session.c` | 消息处理与会话的命令顺序对照 Linux 的 `hfi_msgs.c`、`vdec.c` 和 `helpers.c` |
| 其余文件 | 为本项目编写 |

Linux venus 驱动的版权属于 The Linux Foundation、Linaro 及其贡献者。

`op8dxv` 只通过 `common/venus_ioctl.h` 描述的设备接口与本驱动通信，不含本目录的 GPL 代码。

视频固件不在仓库里，请使用自己手机上的原厂固件。
