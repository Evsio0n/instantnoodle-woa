# IN2010 音频实测版本的文件来源与核验

这份清单用于识别 2026-12-02 在开发机上完成扬声器播放和主麦克风录音的历史组合。端点包的 INF 版本为 **1.0.0.2**，与公开前端 1.0.1.0 的共享协议不同。SHA-256 均以完整文件字节计算；CAT 内的 Windows PE 成员摘要另按 Authenticode 规则计算。[归档清单](sha256.json) · [现场只读回执](live-board.json) · [公开前端及构建要求](../../driver/windows-audio/README.md)

## 轮次和现场读取

| Windows 桌面启动轮次 | 操作与结果 |
| --- | --- |
| 1392 | 播放左右分离的测试音。开发机识别到播放端点，两颗功放进入工作状态，机主确认耳端及底部都听得到。 |
| 1394 | 重复播放两次。记录的两次启动分别为 136 ms 和 39 ms，两次播放均为零写错误、零欠载。 |
| 1398 | 安装带录音端点的 1.0.0.2 包，PnP 输出为 oem13.inf，设备实例 ROOT\MEDIA\0000。默认录音端点交付 6 秒、48 kHz、16 位单声道 PCM，288,000 帧、576,000 字节。后端起流 94 ms，317 次读、零错误。 |

这些是进入 Windows 的轮次；实验室的上一轮返回 fastboot 记录分别标为 1391、1393、1397。1398 的端点包是下表的精确基线；前两轮的测量用于说明较早的播放与时延，不将其归为同一包哈希。[测试层级与验证条件](../audio-verification.md)

随后通过已连接的 Windows 桌面做了两次只读核验。第一次确认两个服务正运行，安装位置的 SYS 文件 SHA-256 与归档签名映像逐字节哈希一致。第二次读出同机音频目录的 21 个文件的大小和 SHA-256。两颗驱动的回执、固件清单、PnP 状态和最近一组计数收录在 live-board.json；21 项全部匹配归档。桌面当时的 Windows 固件枚举没有 IORT。该现象只说明这一已测环境，公开前后端配对的 DMA 集成条件应以其接口文档为准。

## 清单内容

| 校验组 | 数量 | 来源与适用范围 |
| --- | ---: | --- |
| endpoint-package | 3 | 1398 的 op8audio.inf、签名 op8audio.cat 和签名 op8audio.sys。实验归档分别在 op8audio/、其 package/、其 signed/。校验组按安装包平铺文件名组织。 |
| backend-image | 1 | op8adsp/signed/ 中已签的 op8adsp.sys。该服务的记录为单独的已签 SYS；归档中没有给它配对的同名 INF/CAT。 |
| source-inputs | 13 | 当时的端点翻译单元、共享头、PortCls 导入符号清单、构建脚本，以及同版本后端翻译单元和包含片段的哈希。 |
| build-outputs | 4 | 端点、后端各自的历史 ARM64 COFF 对象及签名前 PE；与手机上的已签文件分别记录。 |
| board-firmware | 19 | 从本机提取的 adsp.mdt、加载时对应有文件数据的 17 个分段 adsp.b02–b18，以及两颗 TFA9874 使用的 tfa98xx.cnt。 |
| additional-split-files | 2 | 同一完整固件分发目录中的 adsp.b00 和 adsp.b01。也已从 Windows 端读回并匹配。 |

固件头及所有分段另与原机提取清单、早期独立暂存副本复核。功放 container 是 3,861 字节。此处发布哈希，不附厂商载荷、实录声音、签名证书或私钥。

## 只读验证

从本目录执行以下命令。第一条可在公开仓库内完成。其余命令读取调用者提供的本地副本；不会连接手机、加载驱动或修改注册表。校验器检查清单内列出的文件，额外文件不参与校验。

```sh
python3 -B verify.py --receipt live-board.json
python3 -B verify.py --group firmware-all --directory /path/to/original-audio-firmware
python3 -B verify.py --group endpoint-package --directory /path/to/local-endpoint-package
python3 -B verify.py --group backend-image --directory /path/to/local-signed-backend
python3 -B verify.py --group source-inputs --directory /path/to/private-source-archive
```

如需复查 CAT，在 Windows SDK 的开发者命令提示符对本地完整安装包使用 `signtool verify /v /pa /c op8audio.cat op8audio.inf` 和 `signtool verify /v /pa /c op8audio.cat op8audio.sys`。Windows 策略信任取决于校验主机。归档审计已独立校验 CAT 的签名数学一致性、签名 SYS 的内嵌签名及其 CAT 成员身份；CAT 同名 INF 成员摘要逐字节匹配 INF 的 SHA-256。检查时仅把归档签名者的公钥证书作为本次校验锚点，不能由此推出微软生产签名。历史签名脚本生成的 signed.json 把版本标签写死为 1.0.0.1；这里使用 INF 的 DriverVer、PnP 安装记录和文件哈希标识 1398 的包。

## 原始构建输入与公开版边界

私有归档以 op8audio/ 和 op8adsp/ 为并列目录。端点入口为 op8audio.cpp，引用同目录 op8audio_shared.h；后端的 ring.inc 也引用这份历史共享头。原工具链使用面向 AArch64 Windows MSVC ABI 的 Clang/Clang++、WDK 10.0.26100.0 的内核头与 ARM64 导入库，LLVM 的导入库工具和 lld-link。端点通过 PortCls、KS 与 WDM 接口实现。校验者以归档的两个翻译单元和头重新编译到标准输出；除 COFF 时间戳外，端点 67,266 字节、后端 171,392 字节的对象分别与归档相同。旧签名与签名前映像另外登记，不对全工具链或签名的逐字节再现作承诺。

公开源码的端点与后端应一起构建和重新验证。此目录只提供来源证据和只读比对，不携带历史内核实现或部署步骤。[公开音频回归说明](../audio-verification.md)

## 对应的 RAM 启动固件

第 1392、1394、1398 轮使用同一 PCIe0 untimed 镜像，完整 boot.img 的 SHA-256 是 `1f9f085ead071912fea0794a4524a9fe20d833b3783674dd6fd1b65e59575b34`。该固件的嵌入表记录见[模板指纹](../../edk2/firmware-table-hashes.json)；嵌入数据与运行时可发现的表分别核对。历史音频服务处于 Mode 3，使用这台设备的固件文件。对这份镜像、端点与音频后端的识别不能用另一个 boot 编号的固件名代替。

[板级绑定取证和公开版候选](../../driver/audio-dma/board-binding.md) · [已按原始文件哈希比对的源码子集](source-excerpts/README.md)。公开树保留归档对照资料与部分原始文件；下载这些文件无法单独生成两个历史签名 SYS。
