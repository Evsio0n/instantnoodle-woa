# op8dxv：视频解码的用户态层

op8dxv.dll 把 Windows 的 D3D11 视频解码接到 [op8venus](../op8venus/)，使用 WDDM 2.4 视频函数表。这个 ARM64X DLL 同时包含 ARM64 和 ARM64EC 代码，供原生 ARM64 和模拟 x64 程序加载。只支持逐行 8 位 4:2:0 的 H.264、HEVC Main 和 VP9 profile 0，输出 NV12；不支持加密视频、解码器降采样、10 位、AV1、D3D12 视频和 32 位 x86。

- **状态**：[IN2010 配置](../../../profiles/kona/README.md) 在真机临时启动中验证过。下方命令用于基础配置。
- **安装**：放在高通 D3D11 驱动旁边，并修改显示适配器的 `UserModeDriverName`，见[安装](../README.md#安装)。
- **构建**：`python3 tools/build.py --wdk "/path/to/Windows Kits/10" --lldx /path/to/lld-link op8dxv`，需要较新的 LLD。

## 配置

解码能力查询和解码器创建使用相同的尺寸限制。NV12 图像的宽度为 128 至 4096，高度为 128 至 2304，宽高都须为偶数。H.264 与 HEVC 创建会话时再将编码尺寸分别向上对齐到 16 和 8 的倍数。

默认与高通驱动放在同一目录，无需设置注册表。可选值位于 `HKLM\SOFTWARE\OP8\Dxv`，在进程首次调用 `OpenAdapter10_2` 时读取。此 DLL 也会被高权限进程加载，该键和驱动目录应只允许管理员写入。

| 名称 | 类型 | 用途 |
| --- | --- | --- |
| `RealDriver` | REG_SZ | 高通 D3D11 驱动的完整路径，默认加载同目录的 `qcdx11arm64xum8250.dll` |
| `Log` | REG_SZ | 追加日志的文件路径，默认不写文件 |
| `Async` | REG_DWORD | 默认 0，在 `EndFrame` 内解码并上传。1 启用后台解码，线程创建失败时同步执行 |

## 一帧的处理

1. [op8dxv.c](src/op8dxv.c) 包装适配器的 `CreateDevice`。设备接口符合要求且进程能打开 [op8venus](../op8venus/) 时，拦截视频函数表请求。渲染和视频处理仍由高通驱动执行。
2. `BeginFrame` 选择目标纹理，`SubmitDecoderBuffers` 根据短切片描述收集数据。[h264_head.c](src/core/h264_head.c) 从 DXVA 参数重建 SPS 和 PPS，拒绝 POC 类型 1、切片组和隔行图像。[hevc_head.c](src/core/hevc_head.c) 同样重建 HEVC 的 VPS、SPS 和 PPS，两者共用 [nal_bits.h](src/core/nal_bits.h) 写入位流。[vp9_head.c](src/core/vp9_head.c) 读取关键帧尺寸和隐藏帧的参考槽。
3. `EndFrame` 通过 [defer.c](src/core/defer.c) 提交解码请求。[fit.c](src/core/fit.c) 按纹理尺寸裁剪或复制边缘像素，然后用高通驱动的 `UpdateSubresource` 上传。异步模式会在读取纹理或同步共享纹理时收取待上传的画面。
4. 损坏画面仍可上传，缺失画面跳过上传。连续 120 次损坏或缺失会使解码器失败。`EndFrame` 无返回值，失败状态在下一次 `BeginFrame` 返回 `E_FAIL`。

[arm64x.S](src/arm64x.S) 提供加载配置和 ARM64EC 调用辅助代码，[rt.def](src/rt.def) 列出从 ntdll 导入的函数。本目录采用 MIT 许可。

## 在 Mac 上测试

从仓库根目录运行。三个程序分别检查 NV12 裁剪和补边、同步与异步队列、VP9 头解析。它们不加载 D3D11 或访问 Venus。

```sh
cd drivers/video/op8dxv
out=$(mktemp -d)
clang -O1 -Wall -Wextra -fsanitize=address,undefined -Isrc tests/test_fit.c src/core/fit.c -o "$out/fit" && "$out/fit"
clang -O1 -Wall -Wextra -fsanitize=address,undefined -Isrc tests/test_defer.c src/core/defer.c -o "$out/defer" && "$out/defer"
clang -O1 -Wall -Wextra -fsanitize=address,undefined -Isrc tests/test_head.c src/core/vp9_head.c -o "$out/head" && "$out/head"
```
