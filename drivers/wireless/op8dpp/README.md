# op8dpp：Wi-Fi 地址

op8dpp 让 Wi-Fi 使用手机自己的 MAC 地址。高通的 Wi-Fi 驱动从 DPP 分区取得地址，手机没有这个分区；op8dpp 从 `persist` 分区只读读取，再以同样的接口提供。

- **状态**：日用系统在用。本目录编出的文件在手机上试过。
- **安装**：传统服务，随系统启动（1）。没有设置。
- **构建**：`python3 tools/build.py --wdk "/path/to/Windows Kits/10" op8dpp`

## 工作方式

它提供 `\DosDevices\QcSOCPartitionDevice`，只供内核查询 `QCOM\WLAN.PROVISION` 的长度和内容，拒绝用户态打开。其他项目返回 `STATUS_NOT_FOUND`。

第一次请求时，[op8dpp.c](src/op8dpp.c) 按 GPT 名称查找 `persist`，以只读方式读取 `qca6390/wlan_mac.bin`，最多 4096 字节。[persist_ext4.c](src/core/persist_ext4.c) 解析文件系统和 MAC 地址，不回放日志。需要有效的 Intf0，四个接口都读到过有效的行时返回四个地址，否则只返回第一个。同一接口只保留最后一条有效记录，地址取等号后的 12 位十六进制，须为非零单播地址。结果缓存在内存里，卸载时清除。

服务键只记录状态和计数，不写地址。`State` 为 0 表示尚未读取，1 表示可用，2 表示可重试，3 表示文件不可用。可重试时，由间隔超过两秒的新请求触发，最多尝试六次。`FindStatus`、`Ext4Result`、`FileBytes`、`ProvisionCount` 和 `Served` 可用于定位失败步骤。
