# op8pil

高通的显示驱动 qcdx 通过一个 PIL（Peripheral Image Loader）设备接口加载 GPU 的 zap shader，也用它加载视频固件。手机上没有提供这个接口的驱动，op8pil 补上它。

- **GPU（PAS 13）**：读取镜像、提交元数据、复制各段到保留内存，再由 TrustZone 验证。
- **视频（PAS 9）**：流程相同。验证成功后，如果固件在 EL2 运行，`venus_el2.inc` 补做原本由高通 hypervisor 完成的步骤：设置固件窗口，然后把视频核心放出重置。
- TrustZone 的验证没有改动。只有它返回成功，才会放出重置。

## 设置

| `Parameters` | 作用 |
| --- | --- |
| `VenusNative=1` | 视频核心交给 [op8venus](../video/)；qcdx 的视频加载请求会被拒绝 |
| `VenusNative=0` 或没有 | 视频核心交给 qcdx |

视频固件放在 `System32\drivers\op8venus\venus-in2010.mbn`，请使用自己手机里的原厂文件。

在 EL2 下，视频固件访问内存要经过 SMMU。UEFI 必须先建立这条路由（[Op8Pkg](../../edk2/Op8Pkg/README.md) 的 `QHEE_EL2_VENUS_FW`）；没有它，op8pil 不会启动视频核心。

## 自行编译时

`build.py` 用 `-DVENUS_DEADLINE_S=0u` 关掉一个试验用的保护：启动视频核心 200 秒后，如果没有人写入确认文件，就强制重启。不加这个参数编译，手机会在开机约三分半后重启。
