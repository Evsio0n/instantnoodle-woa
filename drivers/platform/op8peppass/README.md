# 过滤驱动

## Op8PepPass

日用系统以服务名 `IntrTrace` 在开机时加载（Start 0）。它只在 GPU0 设备栈中创建 KMDF 过滤设备，没有 I/O 队列，请求由框架向下转发。没有跟踪输出或配置项。

## Op8SmmuTrace

[扩展 INF](../op8smmutrace/Op8SmmuTrace.inf) 把这支传统驱动装在 `ACPI\OPN0F51` 的下层（Start 3）。它转发请求，记录 GPU SMMU 设备何时启动、切换电源或被移除。它不访问 SMMU 寄存器，也不处理地址转换故障。没有配置项。

[drivers/platform/op8smmutrace/src/op8smmutrace.c](../op8smmutrace/src/op8smmutrace.c) 从 ACPI 表 `OP8H` 取得标记页的物理地址，核对页首签名 `0x3033504d41524550` 后才写入。标记页不可用时仍转发请求。

页内第 44 个 64 位字（从 0 起算）是序号计数器，从第 45 个字开始循环保存最近六条记录。每条依次写入中断时间、事件码与结果、序号。映射成功并核对签名后，先清零第 44 到 63 个字，再记 `1`；添加设备记 `2`，启动记 `0x10`，设置电源记 `0x20` 并带上类型和状态，移除记 `0x30`。启动和设置电源完成时，事件码加上 `0x80` 位并记录下层返回的 NTSTATUS。
