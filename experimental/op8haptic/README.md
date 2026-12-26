# op8haptic：振动

op8haptic 是 AW8697 振动芯片的试验驱动，每次加载只振动一下。它直接操作 SE11 的 I²C 控制器：复位（GPIO72）、识别地址 0x5a 的芯片、校准、写入波形并读回、播放一次短振动，然后进入待机。它没有用户设备，也没有 IOCTL。

- **状态**：不在日用路径上。日用系统有另一个版本，只能手动加载；那个版本把这台手机的出厂校准值写在代码里，所以没有公开。这里的版本从注册表读取 `TrimLra`，还没有在手机上运行过。
- **安装**：传统服务，手动启动。没有设置 `Mode` 时不碰硬件。
- **构建**：用 Visual Studio 编译，见下文。

## 设置

服务键下的 DWORD，加载时读取：

| 值 | 作用 |
| --- | --- |
| `Mode` 没有或 0 | 不碰硬件 |
| `Mode=1` | 只识别芯片 |
| `Mode=2` | 播放一次。需要本机的 6 位校准值 `TrimLra`，以及本机原厂的 `aw8697_haptic_170.bin`，放在只允许管理员写入的系统 drivers 目录 |

驱动检查波形文件的大小、文件头、基地址和校验和，写入后再读回比较，然后选择波形 1，不重复。固件和出厂校准数据不在本仓库。

## 结果

- 开发时的版本读到芯片 ID 0x97，核对了 6118 字节的波形，也看到播放和回到待机；播放较长的效果时，手上能感到振动。
- 公开的版本改了文件路径、校准方式和短振动的内容，只编译和链接过。上机时应看到 `ChipId=0x97`、`Stage=9`、`Err=0`、`RamBytesVerified=6118`，感到一次振动，然后回到待机。能加载不代表成功，要看 `Stage` 和 `Err`。

所有硬件地址都写死在代码里。SE11、它的引脚和时钟只能由一支驱动使用；要与其他驱动并存并支持睡眠，还得改用系统分配的资源。

## 用 Visual Studio 编译

需要 ARM64 工具和 Windows SDK/WDK 10.0.26100.0：

```cmd
msbuild op8haptic.vcxproj /p:Configuration=Release /p:Platform=ARM64
```

MIT。参考：[OnePlus 的 AW8697 驱动](https://github.com/OnePlusOSS/android_kernel_oneplus_sm8250/blob/oneplus/SM8250_Q_10.0/drivers/oneplus/vibrator/aw8697.c)
