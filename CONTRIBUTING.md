# 参与开发

## 目录

```
drivers/<类别>/<驱动>/
  README.md、*.inf     说明与安装文件
  src/                 Windows 部分
  src/core/            不依赖 Windows 的部分：协议、解析、计算
  tests/               在电脑上运行的测试
drivers/common/        两支以上驱动共用的代码和接口
experimental/          不在日用系统上的驱动
firmware/              Op8Pkg；所有 ACPI 表在 firmware/acpi/
```

类别有 `audio`、`display`、`input`、`modem`、`platform`、`power`、`sensors`、`video`、`wireless`。`platform` 放芯片启动和底层支持。

## 命名

| 什么 | 规则 | 例子 |
| --- | --- | --- |
| 目录 | 就是驱动名，全部小写 | `drivers/power/op8gov` |
| 文件 | 小写加下划线，不重复目录已经说明的前缀 | `op8pep/src/cpu/cpu_ppm.c` |
| 头文件 | 每个 `x.c` 配一个 `x.h`，只放别的文件要用的声明 | `keeper.c`、`keeper.h` |
| 内部声明 | 只有 `x.c` 自己用的常量和类型放在 `x_internal.h`，纯寄存器表放在 `x_regs.h`；没有别的文件用到它时，两者合并为 `x.h` | `guard_internal.h` |
| 测试 | `tests/test_*.c` | `tests/test_rpmh.c` |
| `src/` 里的函数 | 大写开头，说明它做什么 | `ReadReg`、`SaveValue` |
| `src/core/` 里的函数 | 小写加下划线 | `dp_edid_read` |
| 固件 | EDK2 的命名 | `Op8ModemDxe.c` |

- `dp_aux.c` 保留 `dp_`，因为 Windows 不允许文件名是 `aux.c`。
- 驱动文件名（`.sys`）、Windows 服务名和 INF 里的名字不要改，已安装的系统依赖它们。

**include**：同一目录直接写文件名；同一驱动从 `src/` 写起，如 `"core/run.h"`；共用的写 `"common/route.h"`。

## 代码与注释

- 排版由 [`.clang-format`](.clang-format) 决定，改完运行 `clang-format -i 文件`。`.clang-format-ignore` 里的数据表不重排。固件用 [`firmware/.clang-format`](firmware/.clang-format)。
- 注释写原因、硬件的要求和来源，不写修改历史，也不写没有验证过的结论。
- 不留空函数。没有做到的事要返回错误，不要假装成功。

## 说明文件

每个驱动的 `README.md` 用简体中文，开头都一样：一段话说明它做什么，然后是**状态**、**安装**、**构建**三行。还没有在手机上运行过的，直接写明。

## 提交之前

```sh
sh tools/test.sh                                            # 全部测试；加上驱动名只运行一支的
python3 tools/build.py --wdk "/path/to/Windows Kits/10"     # 编译驱动
```

新的驱动要加进 `tools/build.py` 和[驱动索引](drivers/README.md)。

**不要提交：**

- 高通、一加或微软的文件，以及从中取出的内容；
- 手机的固件、校准数据、分区内容；
- 序列号、IMEI、MAC 地址、电话号码、网络名称、个人文件路径、密钥和证书。

## 反馈结果

先在[硬件状态](docs/hardware.md)里选一项功能。写明机型、固件和驱动版本、端点或芯片的状态，以及实际的操作和结果。分享日志前，请移除上面列出的个人信息。
