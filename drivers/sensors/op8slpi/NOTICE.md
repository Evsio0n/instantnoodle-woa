# 来源与许可

本目录的 APSL 代码移植自 [Evsio0n/instantnoodle-xnu @ 7ae24f50](https://github.com/Evsio0n/instantnoodle-xnu/tree/7ae24f503c7ae87a873f5dcb62c4a44269bb5ef7)（`xnu/files/bsd/dev`），按 [Apple Public Source License 2.0](../../../LICENSES/APSL-2.0.txt) 发布。上游 README 致谢 HackiOS 与 iphont-xnu-kernel 的 OnePlus 8 工作。

| 文件 | 来源与改动 |
| --- | --- |
| `op8slpi`、`boot`、`route`、`glink`、`service` 的源文件及头文件 | `hk_slpi_boot.c` 等的 Windows 移植，2026-12-02 至 2026-12-18 修改。只保留 Mode 6 服务和两种固件启动路径 |
| `el2.c` | 本项目的 EL2 验证后启动代码，沿用 APSL-2.0 |
| `src/core/`（`see_motion` 除外） | 各文件的许可说明列出上游路径及修改日期。2026-12-18 将协议实现从头文件移到独立编译单元，移除未使用的探测路径。板级数据写入和回滚在 `src/core/oem130.c`，只读目录与文件共用 `src/core/apps_std.c` 中的清单 |
| `src/core/see_motion.c`、`src/core/see_motion.h`、`tests/test_motion.c` | 为本项目编写，MIT |

不包含 SLPI 固件、传感器 registry 文件包和任何单机校准数据。
