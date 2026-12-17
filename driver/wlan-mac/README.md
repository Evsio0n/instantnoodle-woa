# op8dpp

让 Wi-Fi 使用手机自己的 MAC 地址。

高通笔记本把 MAC 放在 DPP 分区，Wi-Fi 驱动通过 `QcSOCPartitionDevice` 读取。手机没有这个分区，所以原本每次开机都会得到一个随机地址。

op8dpp 提供同名的设备，只回答 `QCOM\WLAN.PROVISION` 这一项，内容取自本机 persist 分区里的 `qca6390/wlan_mac.bin`：

- 用 GPT 名称找到 persist，只读；
- `persist_ext4.[ch]` 是一个很小的 ext4 读取器，也能在电脑上编译测试；
- 其他项目一律回答“没有”，Wi-Fi 驱动会走它原有的备用路径；
- 拒绝用户态打开。状态只以计数写进注册表，不写地址。

代码里没有任何一台手机的地址，换一台手机会读到它自己的值。
