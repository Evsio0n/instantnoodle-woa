# op8wd：死机时保留现场

CPU 停转或中断风暴时，op8wd 主动触发 `0xE2` 蓝屏，留下可以分析的记录。所有 CPU 同时停转时，没有 DPC 能执行检查，它也无能为力。

- **状态**：日用系统在用。本目录编出的文件在手机上试过。
- **安装**：传统服务，手动启动（3），登录前由计划任务启动。
- **构建**：`python3 tools/build.py --wdk "/path/to/Windows Kits/10" op8wd`

## 设置与工作方式

| 服务键下的 DWORD | 日用值 | 默认值 | 用途 |
| --- | --- | --- | --- |
| `ThresholdMs` | 8000 | 8000 | 每个 CPU 每 250 ms 更新一次时间戳并检查其他 CPU，超时即蓝屏 |
| `StormPer100ms` | 5000 | 20000 | CPU0 在一个采样周期内的中断数超过此值即计一次，0 关闭风暴检测 |
| `StormSamples` | 3 | 3 | 连续超限次数 |

风暴线程在最后一个 CPU 上运行。线程启动时先取一次中断计数作基准，第一次等待 20 ms 后比较，此后每五次等待比较一次。触发时连续采集五组 GIC 挂起和活动位，显示电源域开启时也读 MDSS 中断状态。若能映射 `OP8H` 指向的区域，文本追加到与 op8usb 共用的 `+0xF000` 标记页。

- 停转的蓝屏参数依次是 `0x4f503857`、停转 CPU、持续毫秒数、检测 CPU。
- 风暴的蓝屏参数依次是 `0x4f503853`、首个活动 SPI、CPU0 中断数、MDSS 状态（未读时为 `0xffffffff`）。

服务键记录 `Cpus`、`ArmedThresholdMs`、`StormArmedPer100ms`、`StormMarker` 和峰值 `StormPeakPer100ms`。风暴检测关闭或线程创建失败时，`StormArmedPer100ms` 为 0，停转检测仍运行。卸载时先等待风暴线程退出，再释放映射。风暴时另写 `StormCpu0Per100ms`、`StormFirstActiveSpi`、`StormMdss`。
