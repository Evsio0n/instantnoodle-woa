# op8dp：USB-C 外接显示器

op8dp 看着 USB-C 接口。插上 DP 或 HDMI 转接器后，它完成供电协商、进入 DisplayPort 模式、把 USB3/DP 共用的 PHY 切到 DP，再告诉高通显卡驱动 qcdx 有一台显示器。开发机的 USB-C 转 HDMI 转接器（RTD2172）接 4K 显示器时，插上约 3 秒自动出图，3840×2160、60 Hz；拔掉后恢复 USB。

- **状态**：日用系统在用。本目录编出的文件与日用文件相同。
- **安装**：传统服务，自动启动（2），`Tell=1`。需要 [op8dpport](../op8dpport/) 和 [op8pep](../../power/op8pep/)。不能与早期的 [op8pd](../../../experimental/op8pd/) 同时运行。
- **构建**：`python3 tools/build.py --wdk "/path/to/Windows Kits/10" op8dp`

## 现在的限制

- 外接显示器时 USB 只剩 2.0，四条高速线都给了 DP。
- 没有验证：转接器反插、开机前就插着、HDMI 声音、分辨率切换、长时间使用。
- 测试期间外屏有过约 30 Hz 的轻微闪烁，停掉反复读取转接器的校验值后不再看到，日用版不做这种读取；原因没有完全证实。
- 用过转接器之后，接电脑的线可能充不进电。
- FSA4480 开关与 [op8adsp](../../audio/op8adsp/) 控制的功放共用 I²C 总线 SE15，没有共用的锁。op8dp 会等总线安静 40 ms 再动。如果正好撞上功放启动，扬声器会到下次重启才恢复。

## 需要的条件

1. [op8pep](../../power/op8pep/) 1.2.21.0 以上：DP 的链路与像素时钟由它按 qcdx 的要求设置。没有这一步，链路训练一定失败。
2. [op8dpport](../op8dpport/README.md)：qcdx 使用的连接器接口，op8dp 经过它报告热插拔。
3. 注册传统内核服务 `op8dp`，自动启动（`Start=2`），`Tell=1`。

| 服务值 | 含义 |
| --- | --- |
| `Tell` | 唯一的输入。1 表示把显示器告诉 qcdx；0 或不存在时只读取显示器资料 |
| `Err` | 最近一次的错误，0 表示成功 |
| `DpActive`、`Hpd` | 是否处于 DP 模式；热插拔电平 |
| `Aux`、`Lanes`、`Rate` | 读取 DPCD 的结果、通道数、最高速率 |
| `EdidGood`、`Width`、`Height` | EDID 是否正确，以及首选分辨率 |
| `Told` | 最后一次告诉 op8dpport 的内容 |

日志在 `C:\op8\op8dp.log`，每次启动重新开始。

## 源码

| 文件 | 内容 |
| --- | --- |
| [keeper.c](src/keeper.c) | 常驻线程：接入、协商、出图、拔出、蓝屏时关闭 VCONN |
| [pd.c](src/pd.c)、[pmic.c](src/pmic.c) | USB PD 2.0（PM8150B）；SPMI |
| [dp_phy.c](src/core/dp_phy.c) | 共用 PHY 在 USB 与 DP 之间切换；补上 qcdx 写错地址的 DP 像素设置 |
| [dp_aux.c](src/core/dp_aux.c) | AUX 通道，读取 DPCD 与 EDID |
| [dp_panel.c](src/core/dp_panel.c) | 外屏启动时，qcdx 会改掉手机屏幕的同步设置，这里改回来 |
| [fsa.c](src/fsa.c) | FSA4480：把 SBU 接到 AUX |
| [tests/test_dp.c](tests/test_dp.c) | 电脑上的测试 |

```sh
python3 tools/build.py --wdk "/path/to/Windows Kits/10" op8dp      # 与手机上的文件相同
```

寄存器的顺序与数值来自 OnePlus 公开的 SM8250 内核（`techpack/display/msm/dp`、`drivers/usb/dwc3`）、手机设备树和 Linux。代码为自写，[MIT](../../../LICENSE)。
