# SLPI 上的 SEE 运动数据

`see-motion.h` 是 Windows 板级驱动中实际使用的 SEE 客户端扩展。它从已发现的传感器 SUID 建立加速度、接近、陀螺仪和磁场订阅，并从 QMI indication 解析事件。输入由调用方提供，头文件不操作硬件。环境光使用上游 wise_light 路径。Windows 对 HID/VHF 的消费端见 [sensors](../sensors/)。

## 宿主机验证

依赖来自 [instantnoodle-xnu](https://github.com/Evsio0n/instantnoodle-xnu/tree/7ae24f503c7ae87a873f5dcb62c4a44269bb5ef7/xnu/files/bsd/dev)，上游文件遵循其 LICENSE/NOTICE。使用已有 checkout 时，也可直接指定其 include 路径。

```sh
git clone --filter=blob:none --no-checkout https://github.com/Evsio0n/instantnoodle-xnu.git upstream-xnu
git -C upstream-xnu sparse-checkout set xnu/files/bsd/dev
git -C upstream-xnu checkout 7ae24f503c7ae87a873f5dcb62c4a44269bb5ef7
cc -std=c11 -Iupstream-xnu/xnu/files/bsd/dev driver/slpi/check_motion.c -o /tmp/op8-check-motion
/tmp/op8-check-motion
```

从本仓库根目录执行。宿主机检查覆盖发现前不发起请求、请求/事务编号选择以及短输入处理。上游的 `tools/fastrpc-test` 另有协议与路由测试。

开发机上由单独的板级服务启动 SLPI、建立 GLINK/QRTR 和 FastRPC、提供机型 registry 文件，再把样本交给 HID 前端。本目录提供其中的事件层；复建整条链还需要 Windows 传输/加载后端、受支持的 DMA 映射、原机 SLPI 固件及配置。该仓库的源代码子集不能独立启动 SLPI。
