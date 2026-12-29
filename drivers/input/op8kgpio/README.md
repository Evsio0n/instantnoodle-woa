# op8kgpio

通过 Windows GpioClx 将 PM8150 的电源、音量加和音量减信号提供给系统 HidInterrupt。控制器只拥有对应 APID 的位 0，卸载时恢复中断极性。

**状态**　在 IN2010 上验证了 OPN0B10、ACPI0011 和按下、长按、松开音量键。长时间待机、唤醒和电源菜单仍需单独验证。

**安装**　与 [控制器和按键 SSDT](../../../firmware/acpi/in2010/README.md) 配套。先用自己的测试证书建立驱动包，将它预置到 Windows 驱动库，再通过临时启动验证。禁止强制绑定旧版 OPN0B09。旧固件和旧版按键驱动应保留作恢复路径。

**构建**　WDK 10.0.26100.0，KMDF 1.15，ARM64 的 msgpioclxstub.lib，clang、llvm-rc 和 lld-link。若 WDK 将类扩展库装在其他目录，可用环境变量 MSGPIOCLXSTUB 指定绝对路径。脚本仅输出未签名 SYS 及版本匹配的 INF。

```sh
sh drivers/input/op8kgpio/build.sh build/buttons
clang -std=c11 -Wall -Werror -fsanitize=address,undefined drivers/input/op8kgpio/test.c -o build/buttons/test-pins
build/buttons/test-pins
```
