# 硬件视频解码

自 2026-12-17 起，开发机的 Edge 和 Windows 媒体播放器经过这两支程序使用 Venus 硬件解码 H.264 与 VP9。

```
程序 → D3D11 → op8dxv.dll ─┬→ 高通 D3D11 驱动（3D、视频处理）
                           └→ op8venus.sys → Venus 固件 → NV12 画面 → 写回 D3D11 贴图
```

| 目录 | 内容 |
| --- | --- |
| [op8venus](op8venus/) | 内核驱动：启动 Venus、HFI 会话、缓冲、逐帧解码。接口见 `op8venus_ioctl.h` |
| [op8dxv](op8dxv/) | D3D11 用户态驱动前面的一层，ARM64X（同时供 ARM64 与 x64 程序使用） |

## 支持范围

- H.264：8 位、4:2:0、逐行扫描。
- VP9：profile 0（8 位、4:2:0）。
- 最高测到 3840×2160。
- 其余情况（隔行 H.264、10 位、POC type 1、slice group）会被拒绝，程序改用软件解码。
- 还没有：HEVC、AV1、D3D12 视频、32 位 x86 程序。由于 Venus 只能有一个主人，高通驱动原有的 HEVC 硬解同时停用。

## 真机结果（2026-12-16 至 12-17）

| 项目 | 结果 |
| --- | --- |
| VP9 整段，144p 至 4K | 622/622 张与 libvpx 逐字节相同 |
| H.264、VP9 经 D3D11 读回，至 4K | 与 ffmpeg、libvpx 相同；ARM64 与 x64 程序都测过 |
| Edge 播放 | 两种格式都是 `D3D11VideoDecoder`，platform = true |
| 1080p60 | 约每秒丢 1 帧（893 帧丢 23，896 帧丢 22） |
| Windows 媒体播放器 | 画面正确 |
| 熄屏待机期间解码 | 结果与软件解码相同 |
| Edge 播放中熄屏再亮屏 | 没有测试 |

## 安装

1. **ACPI**：GPU0 不再描述视频引擎，即从 `ENGS` 拿掉 `VIDEO`，从 `_CRS` 和 `RESI` 拿掉视频寄存器与两个中断。这样 qcdx 不会占用 Venus。
2. **固件**：在 EL2 启动时，UEFI 要为视频固件建立 SMMU 路由，见 [Op8Pkg](../../edk2/Op8Pkg/README.md) 的 `QHEE_EL2_VENUS_FW`。
3. **op8pil**：`Parameters\VenusNative=1`，并把本机的视频固件放到 `System32\drivers\op8venus\venus-in2010.mbn`。
4. **op8venus**：普通内核服务，自动启动。
5. **op8dxv**：放在高通 D3D11 驱动旁边，把显示适配器 `UserModeDriverName` 的 D3D11 项指向它。系统在适配器启动时读取这个值，改完要重启。

没有 op8venus 时，op8dxv 不改动高通驱动的任何函数，但上面第 1 步已经让高通驱动没有硬解。

## 在电脑上测试

```sh
cd driver/video/op8venus && mkdir -p sim
clang -O1 -w -fsanitize=address,undefined -I. test_sim.c hfi_queue.c -o sim/test_sim && sim/test_sim stream.ivf
cd ../op8dxv
clang -O1 -w -fsanitize=address,undefined test_fit.c   -o /tmp/fit   && /tmp/fit
clang -O1 -w -fsanitize=address,undefined test_defer.c -o /tmp/defer && /tmp/defer
clang -O1 -w -fsanitize=address          test_head.c  -o /tmp/head  && /tmp/head
```

- `test_sim` 用假的固件跑完整的会话逻辑，包括固件不回应、回错、中途改变大小等情况。`stream.ivf` 可以是任何 VP9 profile 0 文件，每个封包一帧。
- `dxvtest.exe`（`build.py --tests`）只在自己的进程里换用 op8dxv，可在手机上测试而不改系统设置。测试文件放在 `C:\op8\test\`，格式写在 `dxvtest.c` 的开头。
