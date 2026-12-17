# op8gov

CPU 调频与温度保护。它是系统里唯一写 EPSS 性能寄存器的驱动。

每 40 ms 做一次：
1. **选择频率**：优先采用 Windows 经 [op8pep](../op8pep/) 传来的性能要求；超过 1 秒没有要求时，按最近 200 ms 的 CPU 负载自己估算。
2. **限制温度**：读取 TSENS。最热的一点到 70 °C 时逐级降低上限，回到 65 °C 以下再逐级恢复；到 75 °C 时回到固件的低频设置并保持，直到低于 65 °C。
3. **通知 Windows**：上限改变时告诉 op8pep，由它转告 Windows。

卸载时把固件原来的设置写回去。

两支驱动之间的数据格式在 [op8pep/inc](../op8pep/inc/) 的 `Op8CpuDemand.h` 与 `Op8CpuLimit.h`。参数默认值见[服务设置](../README.md#服务设置)；`PpmDemand=0` 不采用 Windows 的要求，`PpmLimit=0` 不回报上限。运行统计在 `Parameters` 下的 `Stats`、`Ppm`、`Lim`。

温度门槛是为这台手机选的。改高之前请先确认散热。
