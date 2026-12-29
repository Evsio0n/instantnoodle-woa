# IN2010 电源交接与按键

**状态**　与分域温控、4K 解码一起在 IN2010 的 Windows 11 ARM64 上验证过。仓库提供可编译的 DXE 源码和按键 SSDT。完整设备镜像还需要外部的 UEFI 平台和板级输入。

**安装**　`OP8KWAKE` 和 `OP8KEYS` 是一对，替换旧的同名表。不要同时发布旧版 PWAK 或让两个驱动处理同一个 PMIC 中断。保留 SPMI 的电池轮询方法及启动时对 KENA 和 KRES 的板级修正。先预置 [op8kgpio](../../../drivers/input/op8kgpio/README.md)，再切换固件。本文不提供分区写入命令。

**构建**　从仓库根目录运行。验证版使用 ACPICA 20230628。编译器版本可能影响 AML 字节和固定偏移。构建程序会拒绝不相符的布局。

```sh
python3 -B firmware/acpi/in2010/build.py build/tables
acpiexec -b 'execute _SB.KBTN._STA;execute _SB.KBTN._DSD;execute _SB.KBTN._CRS;execute _SB.PWAK._CRS;execute _SB.SPMI.WQKB 0;execute _SB.BMON.CALL' \
    build/tables/fixture.aml build/tables/buttons.aml build/tables/controller.aml
```

fixture 仅用于主机验证，不能装到设备。预期 KBTN 状态为 15，GPIO 控制器有三个窗口，电池计数在 WQKB 调用后递增。

## 带宽、时钟与所有权

[Op8PepTabDxe](../../Op8Pkg/Drivers/Op8PepTabDxe) 在固件完成投票后发布 M1LEASE1。外部固件的时钟保持与 PEP 资源转交必须配对。MC0、SH0、MM2、MM3、ACV 的原始投票值由固件提供，Windows 在解码结束后只能释放自己的增量。没有有效的交接就不能把缺失值当作零。

在现有 IN2010 平台构建环境中准备以下输入。

- `MU` 指向包含 Mu_Basecore 的 Mu-Silicium 树。
- `OP8_CLOCK_INCLUDE` 指向板级时钟协议头文件 EFIClock.h 所在目录。
- `OP8_AML` 包含本机产生的 OP8GMU1.aml、OP8GPU3D.aml、PepSmmu.aml 和 GPU587.aml。版本指纹与校验逻辑见 [prepare_tables.py](../../Op8Pkg/Drivers/Op8PepTabDxe/prepare_tables.py)。输出的 Tables.h 是本地构建输入，不能提交。

```sh
sh firmware/Op8Pkg/Drivers/Op8PepTabDxe/build.sh build/firmware
```

将生成的两个 ARM64 COFF 对象接入现有 DXE，入口为 Entry。打包器还要保留原有 DEPEX、FDF 顺序、板级内存和触摸菜单区域。此程序依赖**特定版本**的 RPMh 驱动和 PEP 表。原测试平台 RPMh FFS 的 SHA-256 为 `4ef84c5ed0149bf6c1fa7ef96dfde8a7a38c8cfe421d949d3cd3cd3196356071`，固件有差异时必须重新核对。不要将本机的 AML、UEFI 模块或菜单数据拷到其他设备。
