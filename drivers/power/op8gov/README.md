# op8gov：CPU 调频与温度上限

op8gov 管理 IN2010 的三组 CPU。Windows 通过 [op8pep](../op8pep/) 请求性能档位；op8gov 读取 TSENS、决定温度上限，并写 EPSS 的 `PERF_STATE`。

- **状态**：日用系统在用。本目录编出的文件在手机上试过。
- **安装**：传统服务，自动启动（2）。设置见下表，默认值就是日用值。
- **构建**：`python3 tools/build.py --wdk "/path/to/Windows Kits/10" op8gov`

## 日用设置

下列值都在服务的 `Parameters` 键下，类型为 DWORD。日用值与默认值相同。

| 参数 | 日用值 | 用途 |
| --- | --- | --- |
| `Mask` | 7 | 位 0、1、2 分别启用Silver（CPU 0–3）、Gold（4–6）和 Prime（7） |
| `PeriodMs`、`AvgWin` | 40、5 | 每轮等待 40 ms，按最近 5 轮估算负载 |
| `MarginPct`、`DownHold` | 125、3 | 负载估算留 25% 余量，按负载估算时连续 3 轮要求降频才下调。Windows 新的较低请求和高于上限的档位立即降下 |
| `CoolDeciC`、`HotDeciC`、`GuardDeciC` | 650、700、750 | 低于 65 °C 恢复，达到 70 °C 限频，达到 75 °C 恢复固件档位并保持 |
| `StepMs`、`StepDeciC` | 50、15 | 降低上限的最小间隔为 50 ms。每次至少降一档，每超过热阈值 1.5 °C 再多降一档 |
| `PpmDemand`、`PpmLimit` | 1、1 | 分别接收性能请求和回报温度上限。只有值为 1 才启用 |

每组优先采用一秒内的有效请求。缺少请求时，按组内最忙的 CPU 估算，负载达到 90% 就取上限。两条路径都受温度上限约束。温度低于 65 °C 后解除保护，每隔至少 500 ms 恢复一档上限。卸载时撤销上限并写回固件档位。

启动时至少要有一个有效的温度读数。运行中若一轮内所有读数都失效，保持当前上限和保护状态，直到取得有效读数。此时仍按原上限处理负载和性能请求。每个失效轮次将 `Errors` 加一，`CurDeciC` 记为 `0x7fffffff`，连续失效只在首轮输出调试日志。

接口见 [common/cpu_demand.h](../../common/cpu_demand.h) 和 [common/cpu_limit.h](../../common/cpu_limit.h)。上限变化至少间隔 250 ms 才通知，期间的中间值可能不发；未变化时约每两秒重发。卸载时的撤销立即发出。

## 二进制记录

`Parameters` 下的 `Result` 记录初始化结果，`Stats` 记录运行统计，`Ppm` 和 `Lim` 分别记录请求和上限。日用配置每 50 轮更新后三项。卸载时写 `Final`、`PpmFinal` 和 `Lim`。布局见 [op8gov.c](src/op8gov.c) 的 `GOV_STATS`、`GOV_PPM`、`GOV_LIM`。
