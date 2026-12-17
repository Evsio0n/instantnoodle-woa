# Windows ARM64 支持状态

对象为 OnePlus 8 IN2010（instantnoodle / SM8250）。下面是开发机在不同临时启动配置上的真机结果，截止 2026-12-17。各项的成功记录来自各自测试轮。本源码整理版的构建范围见[项目首页](../README.md)。

| 功能 | 物理开发机结果 | 仍需验证或实现 |
| --- | --- | --- |
| 固件特权层（EL2） | 固件从 QHEE 接管 EL2；`CurrentEL = 0x8`，EL2 例外记录器与 HOB 正常。2026-12-11 起写入开发机 `boot_a` 作为日用系统，音频与传感器 DSP 在 EL2 下运行（[el2.md](el2.md)） | 长期开机与崩溃恢复；EL2 下的 USB 主机、外接显示、CDSP、蜂窝 |
| Hyper-V / VBS | Windows 以 Hyper-V 为根分区：`HypervisorPresent = True`、VBS status = 2 (running)、`vmms`/`vmcompute` 运行、8 个逻辑处理器；不挂调试器同样成立（2026-12-11），为开发机日用配置 | HVCI 等个别服务策略、`MEM_PROTECT` 交握的清记忆体路径 |
| 内置存储 | 完整 Windows 使用内部 UFS 系统盘，storufs 已启动 | S4 恢复和长期压力测试 |
| CPU | 8 核、8 逻辑处理器；op8gov 按负载与温度调频，三个域最高到 1805 / 2419 / 2842 MHz，Windows 的性能要求经 op8pep 传达（2026-12-15） | 持续性能；SoC 深度睡眠 |
| GPU / 显示 | Adreno 650 的 D3D11.1 离屏绘制通过，64×64 回读两种颜色各 2048 像素；D3D12 完成 24 帧绘制、运算与桌面 Present，像素和运算结果全部吻合；桌面可显示；亮度滑杆 0–100 单调（GPU0 `BLCP`）；Windows 自动亮度随光感变化（2026-12-11） | 长时间负载、HDR；EL2 下使用驱动的非安全模式回退 |
| [硬件视频解码](../driver/video/README.md) | 自写的 Venus 驱动，EL2 日用（2026-12-17）。H.264 与 VP9 到 4K 的画面与软件解码逐字节相同；Edge 为 `D3D11VideoDecoder`，1080p60 约每秒丢 1 帧；Windows 媒体播放器画面正确；熄屏待机期间解码结果正确 | Edge 播放中熄屏再亮屏；HEVC、AV1、10 位、D3D12 视频、32 位 x86 程序 |
| Wi-Fi | QCA6390，5 GHz 实网测速约 440 Mbps 下行、100 Mbps 上行；轮次 1313；使用本机 persist 分区里的 MAC（2026-12-09） | 其他频段、重连与睡眠恢复 |
| 蓝牙 | 通过 Windows 蓝牙文件接收完成传输 | 音频、BLE 与电源转换 |
| USB / OTG | EL1：Windows 经 OTG 枚举 U 盘并只读挂载，3 个文件哈希与电脑一致（USB 2.0，约 34 MB/s）。**EL2 日用系统目前没有 USB 主机功能**：驱动在 EL2 下拒绝建立 SMMU 路由 | EL2 下由固件建立路由；自动角色切换、写入 |
| Type-C PD | EL1：与 USB-C 转 HDMI 转接器协商 5 V / 900 mA 合同并进入 DP Alt Mode（Pin C），HPD 拉高；电池图标能响应插拔 | EL2 下启动；充电方向的更高电压合同与电流实测 |
| 外接 DisplayPort | Alt Mode 与 HPD 已建立，显示驱动收到热插拔并建立外接目标；DPCD AUX 没有回应，外屏尚未出图 | USB3/DP 共用 PHY 的通道模式与供电、AUX、链路训练与出图 |
| I²C | SE11 的 GENI 事务在 Windows 完成；触摸有独立软件 I²C 路径 | 通用 Windows SPB 的逐控制器验证 |
| 触摸与按键 | 内置触摸、音量及电源键事件在桌面实测 | 睡眠和唤醒回归 |
| 振动 | SE11 上的 AW8697 返回 ID 0x97，波形 RAM 回读、播放短振与回待机通过 | 作为 Windows 应用反馈设备的集成 |
| 电池 | BQ27541 与 PM8150B 输入状态可读，Windows 显示电量且响应插拔 | 充电功率和热限流 |
| [内置音频](audio-verification.md) | Windows WaveRT 双声道播放，机主确认上下喇叭均出声；主麦克风经 Windows 单声道端点录音 6 秒，288,000 帧，317 次 DSP 读取零错误；EL2 下播放同样零错误（2026-12-11） | 音量与麦克风电平校准、同时录放、睡眠恢复、USB-C 音频 |
| 传感器 | Windows 从 SLPI 收到 ALS、接近、加速度、陀螺及未校准磁场数据；开发版 Windows HID 通路实测自动旋转；EL2 下加速度、光感有数据，自动旋转经机主确认；光感标为自动亮度首选后，Windows 自动亮度随遮光与强光变化，机主确认（2026-12-11） | 光感校准、磁场校准、长稳及睡眠恢复 |
| NFC / 指纹 | NFC 在 SE1；设备树列出两种屏下 Goodix 模组 | Windows NFC 读卡，确定指纹模组并验收 Hello |
| 蜂窝数据 / 通话 | 同机 XNU 有外置 SDX55M 数据和 VoLTE 参考 | Windows 的 MHI、MBB、IMS 和双向通话 |
| 相机 | 有同机模组与 CSI 路由资料 | Windows ISP 启动、模组适配与连续出帧 |
| 待机 / 休眠 | S0 待机：熄屏进入后可以唤醒，会话保留；SoC 没有进入深度睡眠。S4 未恢复原会话 | 真正的低功耗待机；S4 |

### 如何核验这些结论

- 图形要记录硬件适配器、特性级别及像素读回，再验证窗口 Present。关联 Wi-Fi 后分别测试双向流量。枚举结果只代表驱动启动。
- 环境光用遮挡与放开辨认 lux 曲线。开发机记录约 5 Hz 共 600 个样本，完全遮住时从约 61 lux 降至 3–4 lux。Windows 只在光感回报“自动亮度首选”且不声明颜色字段时才用它调亮度；改动后亮度先跳到分段曲线的起点 55%，再随光线变化（见 [driver/sensors](../driver/sensors/README.md)）。
- 扬声器控制走 SE15 I²C，PCM 数据来自 ADSP tertiary MI2S 的 0x1004 端口。音频和传感器使用不同 DSP 域。
