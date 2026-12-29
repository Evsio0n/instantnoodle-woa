# 硬件视频解码

开发机的 Edge 和 Windows 媒体播放器经过这两支程序使用 Venus 硬件解码 H.264、HEVC 与 VP9。

```
程序 → D3D11 → op8dxv.dll ─┬→ 高通 D3D11 驱动（3D、视频处理）
                           └→ op8venus.sys → Venus 固件 → NV12 画面 → 写回 D3D11 贴图
```

| 目录 | 内容 |
| --- | --- |
| [op8venus](op8venus/) | 内核驱动：启动 Venus、HFI 会话、缓冲、逐帧解码。接口见 `common/venus_ioctl.h` |
| [op8dxv](op8dxv/) | D3D11 用户态驱动前面的一层，ARM64X（同时供 ARM64 与 x64 程序使用） |

[IN2010 日用候选](../../profiles/kona/README.md) 包含配套的 PEP、VP9 队列、视频计数器和构建指令。使用 `--in2010` 生成该配置。

## 支持范围

- H.264：8 位、4:2:0、逐行扫描。
- HEVC：Main（8 位、4:2:0）。
- VP9：profile 0（8 位、4:2:0）。
- 输出为 NV12。一次只能打开一个解码会话，真机最高测到 3840×2160。
- 其余情况（隔行画面、10 位、H.264 的 POC type 1 与 slice group）会被拒绝，是否回退到软件解码由应用决定。
- 还没有：D3D12 视频、32 位 x86 程序。这颗芯片没有 AV1 解码器。

## 开发机上的播放与读回结果

| 项目 | 结果 |
| --- | --- |
| VP9 整段，144p 至 4K | 622/622 张与 libvpx 逐字节相同 |
| H.264、VP9 经 D3D11 读回，至 4K | 与 ffmpeg、libvpx 相同；ARM64 与 x64 程序都测过 |
| HEVC，28 段码流，至 4K | 直接解码与经 D3D11 读回都与软件解码逐字节相同；Edge 播放 720p 至 4K 正常 |
| Edge 播放 H.264、VP9 | 两种格式都是 `D3D11VideoDecoder`，platform = true |
| 1080p60 | 约每秒丢 1 帧（893 帧丢 23，896 帧丢 22） |
| Windows 媒体播放器 | 画面正确 |
| 熄屏待机期间解码 | 结果与软件解码相同 |
| Edge 播放中熄屏再亮屏 | 没有测试 |

## 安装

1. **ACPI**：GPU0 不再描述视频引擎，即从 `ENGS` 拿掉 `VIDEO`，从 `_CRS` 和 `RESI` 拿掉视频寄存器与两个中断。这样 qcdx 不会占用 Venus。
2. **固件**：在 EL2 启动时，UEFI 要为视频固件建立 SMMU 路由，见 [Op8Pkg](../../firmware/Op8Pkg/README.md) 的 `QHEE_EL2_VENUS_FW`。
3. **op8pil**：把本机的视频固件放到 `System32\drivers\op8venus\venus-in2010.mbn`。op8pil 总是把视频固件交给 op8venus。
4. **op8venus**：用服务名 `op8vdec` 注册传统内核驱动 `op8venus.sys`，自动启动（`Start=2`），`Parameters\Trace=0`。
5. **op8dxv**：放在高通 D3D11 驱动旁边，把显示适配器 `UserModeDriverName` 的 D3D11 项指向它。系统在适配器启动时读取这个值，改完要重启。

进程无法打开 `\\.\Op8Venus` 时，op8dxv 仍包装适配器的 `CreateDevice`，并保留高通驱动的设备和视频函数表。上述 ACPI 配置下，高通驱动无法使用 Venus。

## 编译与检查

从仓库根目录运行。两个变量分别指向包含内核头文件和用户态头文件的 Windows Kits 根目录。两套头文件都在同一套件时可用同一路径。

```sh
python3 tools/build.py --wdk "$WDK" --check op8venus
python3 tools/build.py --wdk "$UM_WDK" --check op8dxv
```

`--check` 只编译 C 文件。服务设置、接口和 Mac 上的 clang 测试见 [op8venus](op8venus/README.md) 和 [op8dxv](op8dxv/README.md)。主机测试不运行 Windows 驱动，也不验证真机播放。
