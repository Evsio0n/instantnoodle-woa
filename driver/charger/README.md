# op8charge

KMDF 驱动 `ACPI\OPN0B08` 只调用固件方法 `CCTL`，不直接访问 PMIC，也没有注册表设置。充电策略和保护由固件负责，仓库不包含该方法。缺少它时不轮询，CmBatt 可独立运行。

| CCTL 操作 | 时机 | 设备键下的 `ChargeRuntime` 记录 |
| --- | --- | --- |
| 1 进入 | 进入 D0 | `LastEnter` |
| 2 轮询 | 进入成功后等 100 ms，随后每次成功后等 2 秒 | `LastPoll` |
| 3 离开 | 退出 D0、轮询失败或部分进入错误的清理 | `LastExit`、`LastFaultStop`、`LastEntryCleanup` |

每条二进制记录含求值状态、电源状态、时间戳和固件报告。驱动检查 88 字节报告的签名、版本、长度、操作、错误码和在线状态。`ChargeRuntime` 是易失键。

进入失败仍向 KMDF 报告 D0 成功，错误保存在记录里。轮询失败时停止计时并调用离开操作，退出 D0 时再调用一次并返回其结果。
