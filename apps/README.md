# 配套程序

这里是日用系统上与蜂窝功能配套的普通程序，都用 C# 编写，在手机上用 Windows 自带的编译器（`csc.exe`，C# 5）编译，不需要下载任何东西。

| 目录 | 内容 |
| --- | --- |
| [wifi-calling](wifi-calling/) | Windows 服务 `Op8WifiCalling`：Wi-Fi 通话，以及第二张卡的蜂窝接口 |
| [dialer](dialer/) | 拨号（OP8 Dialer） |
| [messages](messages/) | 短信（OP8 Messages） |
| [shared](shared/) | 两个程序共用的界面与双卡代码 |

它们都依赖 [op8mdm](../drivers/modem/op8mdm/README.md)。**不支持紧急呼叫。**

## Wi-Fi 通话服务

Wi-Fi 通话由数据机自己完成，服务只负责传递：Wi-Fi 连上时告诉数据机，把数据机的 IKE、ESP 封包送到运营商的网关，再把回应送回去。封包和密钥只在内存里经过，不写日志。

| 文件 | 内容 |
| --- | --- |
| [Service.cs](wifi-calling/Service.cs) | 服务本身、每张卡的选项 |
| [Carry.cs](wifi-calling/Carry.cs) | 封包传递与隧道 |
| [Names.cs](wifi-calling/Names.cs)、[Second.cs](wifi-calling/Second.cs) | 蜂窝接口的名称；第二张卡的接口 |
| [service.ps1](wifi-calling/service.ps1) | `-Act Install`、`Remove`、`Look`（以管理员身份运行） |

选项在 `HKLM\SOFTWARE\Op8\WifiCalling` 的 `Mode1`、`Mode2`（两张卡各一个）：0 关闭，1 蜂窝优先，2 Wi-Fi 优先。也可以在拨号程序的设置页修改。数据机需要知道当前接入点的地址，由驱动直接向 Wi-Fi 驱动查询，程序看不到它。

安装后要重启，或手动启动服务。换到另一个接入点没有测试过。

## 拨号与短信

```powershell
powershell -ExecutionPolicy Bypass -File apps\build.ps1 -App Dialer    # 或 Chat
```

编译结果在 `%ProgramData%\Op8\Apps\<程序>\new\`。把它复制到上一层文件夹，再运行 `apps\install.ps1` 建立桌面快捷方式。

- **OP8 Dialer**：拨号、接听、按键音、免提、贴近耳朵时关闭屏幕、USSD、通话记录、联系人、Wi-Fi 通话设置。通话记录用 DPAPI 加密保存在当前用户的 `%LOCALAPPDATA%` 下。
- **OP8 Messages**：两张卡的短信。发送和接收都经过 Windows 的短信接口。
- 加 `-Demo` 运行时只显示虚构的号码，适合截图。

**与手机上版本的关系：** 程序源码与日用版相同，只改了注释。`build.ps1`、`install.ps1` 和 `service.ps1` 的文件夹改成了通用位置，改后没有在手机上运行过。

## 来源

- 拨号程序的界面改写自 [woadialer](https://github.com/WOA-Project/woadialer)（提交 `ee6e2b3`，[MIT](licenses/woadialer.txt)），短信程序改写自 [Chat](https://github.com/WOA-Project/Chat)（提交 `823cdac`，[MIT](licenses/Chat.txt)）。原程序是 UWP，这里改成 WPF，通话改用 op8mdm 的接口。
- `shared/Fluent.xaml` 的电话图标来自 Google 的 Material Icons（Apache-2.0）。
- 其余代码为本项目编写，[MIT](../LICENSE)。
