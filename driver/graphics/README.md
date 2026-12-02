# Adreno 650 on IN2010

The Windows port uses a modified Qualcomm kernel display driver. See [driver revisions, hardware evidence, and the four-instruction MDSS patch](port.md). The package verifier checks the pinned vendor input; the offline patch tool reproduces the final display-specific instruction changes.

## D3D11 readback

This ARM64 user-mode console program checks the render path used by the original board bring-up. It selects the non-software adapter named Adreno 650, creates a D3D11 device on it, clears a 64×64 texture blue and rasterizes a red triangle covering the left half. It copies the result to a staging texture and checks every pixel using the returned row pitch.

The release implementation uses the public SDK interfaces and compiles its own HLSL at runtime. It prints results to standard output and only needs ordinary desktop user privileges. It requires Windows' D3D11, DXGI and D3DCompiler_47 libraries. Build in a Visual Studio ARM64 Developer Command Prompt with the Windows SDK installed:

```cmd
cl /nologo /EHsc /std:c++17 /O2 /W4 adreno_readback.cpp /link d3d11.lib dxgi.lib d3dcompiler.lib
adreno_readback.exe
```

Success returns code 0 and reports the selected adapter, feature level and zero incorrect pixels out of 4096. Adapter discovery, D3D creation, shader compilation, rendering/readback and mismatches each have error output. This off-screen test measures rasterization and readback; panel scanout, video decoding, HDR, refresh rate and sleep need their own tests.

Original source and shaders, MIT. [Direct3D 11 API](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/)
