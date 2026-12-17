# 来源与许可

本目录移植自 [Evsio0n/instantnoodle-xnu @ 7ae24f50](https://github.com/Evsio0n/instantnoodle-xnu/tree/7ae24f503c7ae87a873f5dcb62c4a44269bb5ef7)（`xnu/files/bsd/dev`），按 [Apple Public Source License 2.0](../adsp/LICENSE-APSL-2.0.txt) 发布。上游 README 致谢 HackiOS 与 iphont-xnu-kernel 的 OnePlus 8 工作。

| 文件 | 来源与改动 |
| --- | --- |
| `op8slpi.c`、`boot.inc`、`glink.inc`、`als.inc`、`route.inc` | `hk_slpi_boot.c` 等的 Windows 移植，2026-12-02 至 12-15 修改 |
| `el2.inc` | 在 EL2 下补做验证之后的启动步骤，为本项目编写 |
| `xnu/` | 上游头文件。`hk_wise_sample.h`、`slpi_glink_core.h`、`slpi_oem130_trial.h`、`slpi_oem130_words.h` 为 Windows 版修改过，其余只加了许可说明 |
| `see-motion.h`、`check_motion.c` | 为本项目编写，MIT |

不包含 SLPI 固件、传感器 registry 和任何校准数据。
