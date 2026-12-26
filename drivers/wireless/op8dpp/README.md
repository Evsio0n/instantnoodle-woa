# op8dpp

这支传统驱动随系统启动（Start 1），没有配置项。手机没有高通笔记本的 DPP 分区。它提供 `\DosDevices\QcSOCPartitionDevice`，只供内核查询 `QCOM\WLAN.PROVISION` 的长度和内容，拒绝用户态打开。其他项目返回 `STATUS_NOT_FOUND`。

第一次请求时，[op8dpp.c](src/op8dpp.c) 按 GPT 名称查找 `persist`，以只读方式读取 `qca6390/wlan_mac.bin`，最多 4096 字节。[persist_ext4.c](src/core/persist_ext4.c) 解析文件系统和 MAC 地址，不回放日志。需要有效的 Intf0，四个接口都读到过有效的行时返回四个地址，否则只返回第一个。同一接口只保留最后一条有效记录，地址取等号后的 12 位十六进制，须为非零单播地址。结果缓存在内存里，卸载时清除。

服务键只记录状态和计数，不写地址。`State` 为 0 表示尚未读取，1 表示可用，2 表示可重试，3 表示文件不可用。可重试时，由间隔超过两秒的新请求触发，最多尝试六次。`FindStatus`、`Ext4Result`、`FileBytes`、`ProvisionCount` 和 `Served` 可用于定位失败步骤。
