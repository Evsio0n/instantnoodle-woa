# qcdx：Adreno 650 显卡

手机的显卡和屏幕使用高通的闭源驱动 qcdx，本仓库只有适配它的说明和工具，不含任何高通文件。

- **状态**：日用系统在用，是改过的高通驱动。改了什么、依据是什么，见 [port.md](port.md)。
- **安装**：自行准备高通的驱动包，用这里的工具核对和修改。
- **构建**：没有驱动要编译。

| 文件 | 内容 |
| --- | --- |
| [port.md](port.md) | 驱动的来源、修改和硬件上的结果 |
| [apply_mdss.py](apply_mdss.py) | 离线修改显示部分的四条指令 |
| [apply_daily.py](apply_daily.py)、[daily-patches.json](daily-patches.json) | 日用系统对其他高通文件的修改 |
| [verify_kona_dxkm.py](verify_kona_dxkm.py)、[kona-dxkm-manifest.json](kona-dxkm-manifest.json) | 核对高通驱动包是不是指定的版本 |
| [panel-rom.md](panel-rom.md)、[make_panel_rom.py](make_panel_rom.py) | 生成 `GPU0._ROM` 的屏幕描述 |
| [adreno_readback.cpp](readback/adreno_readback.cpp) | D3D11 渲染检查程序 |

## 检查 D3D11 渲染

[adreno_readback.cpp](readback/adreno_readback.cpp) 是普通的 ARM64 命令行程序。它选择名为 Adreno 650 的硬件适配器，建立 D3D11 设备，把 64×64 的纹理清成蓝色，画一个盖住左半边的红色三角形，再读回来逐个像素检查。

它只用公开的 SDK 接口，HLSL 在运行时编译，普通用户权限即可，需要 Windows 的 D3D11、DXGI 和 D3DCompiler_47。在 Visual Studio 的 ARM64 Developer Command Prompt 里编译：

```cmd
cd readback
cl /nologo /EHsc /std:c++17 /O2 /W4 adreno_readback.cpp /link d3d11.lib dxgi.lib d3dcompiler.lib
adreno_readback.exe
```

成功时返回 0，并显示适配器、功能级别和 0 个错误像素（共 4096 个）。寻找适配器、建立设备、编译着色器、渲染读回和像素不符各有错误信息。它只检查渲染和读回；屏幕输出、视频解码、HDR、刷新率和睡眠要另外测试。

程序和着色器为本项目编写，MIT。参考：[Direct3D 11](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/)
