# op8sens：Windows 传感器

op8sens 把 [op8slpi](../op8slpi/) 送来的样本变成 Windows 的 HID 传感器：加速度、光照、陀螺仪和接近。两支驱动通过 `\Callback\Op8Sensors` 交换 `OP8_SAMPLE`，格式见 [common/sensor_sample.h](../../common/sensor_sample.h)。它不直接访问传感器，没有用户态接口，也没有注册表设置。

- **状态**：日用系统在用。本目录编出的文件还没有在手机上运行过。
- **安装**：[op8sens.inf](op8sens.inf)，根设备 `ROOT\OP8SENS`，使用 Windows 自带的 VHF 作为下层过滤驱动。
- **构建**：`python3 tools/build.py --wdk "/path/to/Windows Kits/10" op8sens`

## 报告

[VHF 描述符](src/descriptor.c)共 1309 字节，使用 HID 传感器页 `0x20`。报告编号与样本种类的编号是两套。

| 报告 | 内容 |
| --- | --- |
| 1 | 加速度，单位 0.01 g，各轴取反 |
| 2 | 光照，单位 0.1 lux。Feature 报告里设置了 AutoBrightnessPreferred（`0x04E2`） |
| 3 | 角速度，单位 0.01 度/秒 |
| 4 | 远近：Human Presence（`0x04B1`），Windows 用它判断“检测到”；另有名义距离 10 或 100 mm |

磁场样本没有对应的报告。回调在 PASSIVE_LEVEL 同步执行，返回之前样本归 op8slpi 所有。20 ms 的计时器检查有没有新样本，每个传感器默认每 100 ms 报告一次；接近样本会清除上次发送的时间，所以下一次检查就会送出。

`GET_INPUT_REPORT` 返回最近一份报告的副本，事件字节为 `SEL_EVENT_POLL_RESPONSE`。`SET_FEATURE` 更新本机保存的报告方式、电源、间隔和灵敏度，其中只有报告方式和间隔影响发送，这些变化都不会传给 op8slpi。报告方式和电源是从 1 开始的选择位置，范围 1–6；任何一个超出范围时，返回 `STATUS_INVALID_PARAMETER`，所有设置保持不变。

## 记录

服务键记录初始化状态、`DescBytes`、`Notified`、`LastSubmit`，以及每份报告的计数和设置（`S1`–`S4`、`T1`–`T4`、`R1`–`R4`）。设备出现但没有样本时，先看 `Callback`。

## 用 Visual Studio 编译

需要 ARM64 工具和 Windows 11 SDK/WDK 10.0.26100.0：

```cmd
msbuild op8sens.vcxproj /p:Configuration=Release /p:Platform=ARM64
```

MIT。WDK 与 VHF 按微软各自的条款使用。参考：[VHF 接口](https://learn.microsoft.com/en-us/windows-hardware/drivers/hid/virtual-hid-framework--vhf-)、[HID Usage Tables](https://usb.org/hid)
