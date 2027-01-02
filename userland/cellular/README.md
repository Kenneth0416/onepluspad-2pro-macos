<!-- SPDX-License-Identifier: BSD-2-Clause-Patent -->
# Sm8750Cellular 蜂窝状态、MAP 数据与短信文本

**已接入公开 GLINK 接收、QRTR 状态、普通 MAP v1 数据帧、短信文本编解码、可选通话状态及 macOS 网络服务变化通知。** [一加 13 上游支持表](https://github.com/yzddmr6/oneplus13-macos/blob/c498efb4bbafe668628a8542766c61fc3ac18fcc/README.md#L88)仍列蜂窝为不支持。这里没有访问手机、基带、分区、用户账户或真实网络。没有发起移动数据会话、收发短信或拨打电话。PJZ110 国行 16 GB + 512 GB、ColorOS 16.0.10 的可用服务实例、所选卡及实际网络状态均未知。

## 代码和调用契约

[Cellular.c](Cellular.c) 复用 core 的 [QcomQrtr.c](../../drivers/soc/power/Sm8750Power/QcomQrtr.c)。它在专属 MPSS 链路上按精确实例发现服务，跟踪事务和状态通知。默认使用五种不带参数的 QMI 状态查询。启用语音状态时增加 IMS 注册查询。其余服务公告不会占满路由表。同一服务与实例在同一节点出现多个端口时暂停查询，直至只剩一个端口。

| 服务 | 查询 / 通知 | 结果 |
| --- | --- | --- |
| UIM 0x0B | 0x2F / 0x32 | 依据 GW Primary 指向的卡槽和应用，只有在卡存在、应用类型为 SIM 或 USIM 且应用状态为 Ready 时报告就绪。跳过应用标识等无关字段 |
| NAS 0x03 | 0x24 / 0x24 | 注册状态、分组域附着、制式位集、已注册公共陆地移动网络的 MCC、MNC 与运营商描述。可同时保留 LTE 和 NR，未据此推断组网方式 |
| WDS 0x01 | 0x22 / 0x22 | 该客户端的承载状态和重配置提示。不能推断其他客户端的承载状态 |
| WDS 参数（可选） | 0x2D / 无 | 只在已有会话上使用掩码 `0x0000A310`，查询地址族、地址、前缀、网关、DNS 和 MTU |
| WMS 0x05 | 0x4A / 0x4B | 短信传输网络的注册状态。没有读取、存储和发送消息的接口 |
| IMSA 0x21 | 0x21 / 0x24 | IMS 上报的短信与语音服务和 WLAN、WWAN 或 IWLAN 接入情况。缺省字段保持未知 |
| IMSA 注册（可选） | 0x20 / 0x23 | 单独记录 IMS 注册阶段、注册接入方式，与服务可用性分开 |
| VOICE 0x09（可选） | 仅 0x2E 通知 | 汇总普通语音及 IP 语音的状态与模式。不请求可能附带号码的完整通话信息 |

[Cellular.h](Cellular.h) 供一个串行执行的传输所有者使用。每次链路上线都使用新的 `struct cell_link` 和已分配的本地端口，旧链路的未送达帧必须由传输层丢弃。实例由同一订阅的实际服务选择结果给出。

1. 独立 MPSS IPCRTR 端点就绪后，调用 `cell_start(link, queue, context, local_node, first_port, instances)`。实例数组按 `enum cell_source` 的 UIM、NAS、WDS、WMS、IMSA 顺序传入，采用 `version | (instance << 8)`。保留从 `first_port` 起的五个本地端口。回调只同步复制待发送帧并排队，成功返回 0，不能重入。不要将已启动的结构体移动或复制。
2. 每个 QRTR v1 数据报调用一次 `cell_receive`。返回 0 表示已处理，1 表示已处理但仍欠流控确认，此时在可写事件中调用 `cell_flush`，返回 0 后继续收包。负值表示输入或链路不可用。读取 `link->status.source[i]` 判断对应字段是否有效。网络描述是按 `name_length` 计数的字节串，不能当作以零结尾的 C 字符串。MNC 位数为 0 时保留未知宽度。
3. 只接受当前端口、事务和消息匹配的答复。更晚的状态通知使旧查询失效。本库不设置通知订阅。传输层已有超时事件时将保存的 `link->waiting[i]` 传入 `cell_expire(link, i, transaction)`。使用 `cell_refresh` 刷新过期、已失效或排队失败的状态。主卡变化后的旧注册和承载不能继续使用。对于选卡变更或链路重建，先停止旧端点，再用新实例启动。
4. 使用 [CellularNetwork.h](CellularNetwork.h) 的 `cell_macos_data_state(&link->status, bsd_name)` 读取与同一承载对应的网络服务。接口名必须由真实数据驱动提供，不可用无线局域网接口替代。仅在当前网络位置中有唯一的已启用匹配服务时查询该服务的 IPv4 和 IPv6 状态，再校验接口名并统计地址数组是否非空。不会输出地址、修改网络设置或主动发包。系统读取失败或服务冲突时返回未知。只有主卡就绪、已注册且已分组附着、WDS 已连接且无需重配、匹配服务存在已配置地址时，才返回 `CELL_CONFIGURED`。该值不证明 DNS、默认路由或互联网可达。
5. 收到链路关闭事件时调用 `cell_stop`。释放端口和传输队列由所有者完成。

## 内部基带控制通道

[CellularGlink.h](CellularGlink.h) 将上述生命周期接到现有的 [QcomGlink](../../drivers/soc/power/Sm8750Power/QcomGlink.c)。这是状态控制通道。IP 数据走提供方持有的独立端点。

1. MPSS 链路所有者给出已初始化的独立 GLINK 边、真实本地节点、已保留的五个连续端口、所选订阅的服务实例和接收缓冲区。将固定地址的 `struct cell_mpss` 清零后调用 `cell_mpss_bind`。存储长度为总字节数，按 count 均分，每个缓冲区需容纳完整 QRTR 数据报。缓冲区大小由链路所有者按实际协商设置。不要借用 ADSP 或 WLAN。绑定只注册被动打开的 `IPCRTR`，不创建内存映射，不启动基带。
2. 在同一串行所有者上调用原有的 `qcom_glink_poll`。完整报文在 `QcomGlink.c` 的 `handle_data` 中按接收槽重组，交给 `cell_receive` 后即可归还缓冲区。每次 poll 后调用 `cell_mpss_drain`。它先交付 HELLO 和流控确认，再交付仍与当前路由和事务匹配的状态查询。`CELL_MPSS_BLOCKED` 时等原有可写事件，不忙等。主动刷新仅使用 `cell_refresh(&client->link, source)`，随后 drain。超时调用 `cell_expire`。
3. 从 `client->link.status` 读取同一串行线程上的状态。通道关闭时清空状态和发送槽，重新打开时延续事务序列。重新选卡需更新订阅绑定。链路损坏时由所有者结束旧边。先停止分发，再调用 `cell_mpss_end`，随后销毁边。接收存储需持续到边销毁。用户态进程不应直接接触硬件 FIFO。
4. macOS 进程在同一运行循环线程上创建清零的 `struct cell_network_watch`。调用 `cell_network_observe(&watch, bsd_name, changed, context)` 后同步收到首份快照。配置变化时重新匹配实际 BSD 接口，只有已启用状态或 IPv4、IPv6 配置有变化时再次回调。读取失败或匹配不唯一传 NULL。快照仅在回调期间有效，使用 `cell_data_state` 汇总同一订阅的状态，结束时调用 `cell_network_cancel`。通知不包含地址内容，不修改系统配置。

[Linux v6.18 的 QRTR 通道](https://github.com/torvalds/linux/blob/v6.18/net/qrtr/smd.c#L20-L100) 使用 IPCRTR。[确认处理](https://github.com/torvalds/linux/blob/v6.18/net/qrtr/af_qrtr.c#L217-L237) 按目的节点和端口重置流控计数。每个端口保留一个流控确认，每种状态各保留一个待发查询。未复制 Linux 实现。Apple 的 [SCDynamicStore](https://github.com/apple-oss-distributions/configd/blob/585b7f2fca293f4642d21d15c5daf187f63c4796/SystemConfiguration.fproj/SCDynamicStore.h#L145-L150) 提供会话创建、运行循环源和订阅机制，见第 145、224、411 行。

## 可选的只读通话状态

保留原五项实例数组。若提供方已有同一订阅的 VOICE 状态通知，另保留第六个连续端口。原始 QRTR 在 `cell_start` 后、首帧前调用 `cell_watch_voice(link, instance)`。GLINK 则在 `cell_mpss_bind` 后、首次轮询前调用 `cell_mpss_watch_voice(client, instance)`，通道重开时自动重新绑定。两者均传准确的 VOICE 实例，成功返回 0。使用方需随头文件一起重编。

- `source[CELL_IMS_REG]` 对应 `ims_registration`，与 `source[CELL_IMSA]` 对应的 `ims.voice` 和 `ims.voice_access` 复用一个端口，分别跟踪事务及失效。注册或服务可用均不能证明已有通话。
- 仅当 `source[CELL_VOICE] == CELL_VALID` 时读取最新完整通知的 `calls`。首份通知前状态未知。`current` 是未标为已结束的普通通话记录数，`count[状态][类型][模式]` 包含该通知中的结束记录。仅保留计数。模式按 VOICE 原样区分 CDMA、GSM、UMTS、LTE，其他为未知。不依据 NAS、IMS 或 IP 语音推断 VoLTE 或 VoNR。该端口不发送查询或控制指令。

## 单承载 MAP v1

[CellularMap.h](CellularMap.h) 只供已配置独占数据端点的提供方使用，与上述控制通道串行执行。修改了 `cell_status`、`cell_link` 和 `cell_mpss` 的布局，使用方需一起重编。

可在绑定前对就绪的 WDS 客户端调用 `cell_wds_request(link, generation)`，经 GLINK 时再调用 `cell_mpss_drain`。按 `CELL_WDS_SETTINGS` 处理超时，失败或失效后用更大代次重查。`cell_wds_current(link, generation)` 返回当前代次借用的单族参数，使用前重查。启用后，`cell_map_bind` 要求同代次，`families`、`mtu` 可置零采用查询结果，非零必须相符。系统状态还要求绑定完成且对应地址族已配置，未核对地址值。

1. 确认同一订阅的 WDS 两端节点和端口、实例、独占 MUX（1–254）、普通无卸载格式、IP 族与 MTU，分别填写收发整批字节数和包数上限，以及不填充或四字节对齐方式。提供方以递增非零 `generation` 标记本次承载及其每一项排队工作。调用 `cell_map_bind` 返回 0 才能使用。库内不协商格式，不分配 MUX，不创建承载。
2. `cell_map_encode` 写入一批完整原始 IP 包，返回实际提交字节数。`cell_map_decode` 校验整批并返回借用的 IP 视图数。收发返回 0 时整批丢弃。输入和输出不得重叠。只接受已完成校验和处理的普通 IP 包，IP 栈负责实际校验。拒绝命令、扩展头、其他 MUX 及长度不符的帧，需命令流控或卸载的端点不可绑定。
3. UIM、NAS 或 WDS 刷新期间暂停。失去就绪状态、路由或链路，或收到 WDS 重配置时，旧绑定作废。提供方另行获知端点失效时调用 `cell_map_unbind`。在队列实际提交或交付前用原始代次复查 `cell_map_active`，失效后排空旧端点并重新确认。不可用新代次重标旧数据。
4. 采用 IOKit 的提供方可用 [CellularMapIOKit.h](CellularMapIOKit.h) 直接传入已有、内核可访问、由 CPU 独占的 `IOBufferMemoryDescriptor` 范围。收包只传本次完成的字节数，所有视图用完前保留该描述符且不改写。发送只提交返回的字节数。端点生命周期和所有权同步由提供方负责。

可选 [CellularBSD.h](CellularBSD.h) 通过 `make -C userland/cellular bsd ARCH=arm64e KERNEL_CPPFLAGS="$KERNEL_CPPFLAGS" OUT="$PWD/build"` 生成内核静态库。XNU ac9718fb 的 `bsd/net/kpi_interface.h` 和 `bsd/sys/kpi_mbuf.h` 自 macOS 10.15.4 标为弃用。只供已持有原始 IP 蜂窝 ifnet、协议分流和独占端点的控制器使用，不创建接口或配置网络。

在同代 WDS 查询和 MAP 绑定后调用 `cell_bsd_bind`，核对控制器、接口类型、状态、地址、MTU 及无卸载条件。与链路串行，地址变化时在可阻塞线程调用 `cell_bsd_recheck`。接收完成时调用 `cell_bsd_input` 将整批交给 `ifnet_input`。输出回调通过 `cell_bsd_output` 移交完整 mbuf 列表，提供方非阻塞复制后才可返回成功。保留原代次直至硬件提交，按真实完成情况统计。接口撤销前调用 `cell_bsd_cancel`，MAP 失效时自动取消该代工作。

## 用户态普通文本短信

[CellularSms.h](CellularSms.h) 只转换内存中的 3GPP TPDU，不含短信中心信封。文本为本机字节序、显式长度的 16 位 BMP 字符，不含终止符。输出传 NULL 且容量为零可先测长度。返回 0 时整组拒绝，不写输出。

- `cell_sms_encode` 返回 SMS-SUBMIT 段数。显式传入带加号的国际号码（校验语法，不判断实际归属）、首段引用号和分段引用号。优先 GSM 7 位，单条 160、分段 153 个编码单元。扩展字符占两个单元，不跨段拆开。其他普通 BMP 文本统一用 UCS-2，单条 70、分段 67 字。拒绝代理项和超过 255 段的输入。
- `cell_sms_decode` 接收同一订阅的一组完整 SMS-DELIVER，返回文本字符数。支持乱序及 8 位、16 位分段引用，核对数字来源、编码和分段信息，不输出号码或时间。只接受 PID 0、DCS 0 或 8，用户数据头只允许分段。
- `cell_sms_ready` 只判断主卡就绪、NAS 已注册和 WMS 完整服务，三项都需有效。不依赖 WDS。编码不会发送，状态不能保证投递。

## 编译与接入

在独立目录或已合并的 core 根目录运行。若只复制了 `userland/cellular`，给 make 传入 `CORE` 的绝对路径。主机测试使用 C11 和 Clang 或 GCC 的 AddressSanitizer、UndefinedBehaviorSanitizer。测试中的 SystemConfiguration 对象替身仅随 `make test` 编译，未参与 Darwin 构建。

```sh
make -C userland/cellular test CC=clang OUT="$PWD/build"
```

Apple SDK 原生构建包含 [CellularNetwork.c](CellularNetwork.c)。在安装 Xcode 的 Mac 上执行，最低系统版本为 macOS 14。将 `ARCH` 切换为目标进程使用的架构，core 工程的原生工具使用 arm64e。直接并入已有进程时，将 Cellular.c、CellularGlink.c、CellularMap.c、CellularSms.c、CellularNetwork.c、QcomQrtr.c、QcomGlink.c 各编译一次，包含本目录和 `drivers/soc/power/Sm8750Power`，链接 CoreFoundation 与 SystemConfiguration。需要签名及纳入构建清单时，沿用 core 的 `tools/build-support/utilities.py`。没有已接通的传输进程，故未创建开机任务。

```sh
make -C userland/cellular macos ARCH=arm64 SDKROOT="$(xcrun --sdk macosx --show-sdk-path)" OUT="$PWD/build"
```

LLVM 的 cross 目标含 GLINK、QRTR、状态、MAP v1 和短信文本。需外部 [Zig 0.14.1 的 libSystem.tbd](https://github.com/ziglang/zig/blob/0.14.1/lib/libc/darwin/libSystem.tbd)，SHA-256 为 `cdb2217019505764ef1c0ede11f4702e5cbc8900aae7759bd08aed08ba5e6b33`。该文本链接声明无需随成品分发。此处以其已存放在当前目录为例。

```sh
make -C userland/cellular cross kernel SYSTEM_TBD="$PWD/libSystem.tbd" OUT="$PWD/build"
llvm-otool -hv build/arm64/libSm8750Cellular.dylib build/arm64e/libSm8750Cellular.a
llvm-otool -L build/arm64/libSm8750Cellular.dylib
```

LLVM 19.1.7 已链接 arm64 Mach-O 动态库，外部依赖仅 libSystem。arm64e 用户态静态库包含六个可重定位对象。短信模块不参与内核构建。kernel 目标另编译 arm64 和 arm64e 的链路所有者归档，使用 KERNEL 以启用原有的共享内存屏障。已具有公开 XNU 和 IIG 头文件的内核工程可运行 `make -C userland/cellular iokit ARCH=arm64e KERNEL_CPPFLAGS="$KERNEL_CPPFLAGS" OUT="$PWD/build"`，生成包含 C++ 缓冲区适配器的 `libSm8750CellularIOKit.a`。内核工程已包含 QcomGlink 或 QcomQrtr 时复用同一份实现。系统网络通知代码已用 Apple 公开声明做对象编译检查。未用 Apple SDK 完成框架链接、加载与运行，也没有在手机上测量信号或网络。

## 硬件前提

- **移动数据**。当前 [Sm8750Qrtr.c](https://github.com/yzddmr6/onepluspad-2pro-macos/blob/82319bd5ccc740282f579674cf08b841c09c13ad/drivers/soc/power/Sm8750Power/Sm8750Qrtr.c#L2) 使用 ADSP，[WifiQrtr.h](https://github.com/yzddmr6/onepluspad-2pro-macos/blob/82319bd5ccc740282f579674cf08b841c09c13ad/drivers/soc/wifi/Sm8750Wifi/WifiQrtr.h#L5) 使用 WLAN。仍缺可用的 MPSS 硬件端点及所有者、向 macOS 交付状态的系统服务、同订阅的实际数据承载、IPA 数据端点及实际格式确认、BSD 接口、地址和路由服务。
- **短信**。实际收发仍缺同一订阅的 WMS 点对点服务、运营商短信中心与传输方式确认、授权收发及回执处理。没有调制解调器消息读写、自动发送或持久化。
- **普通语音**。仍需运营商支持的 IMS、VoLTE 或 VoNR 通话控制、语音上下行音频路由和通话麦克风联调。WWAN 与已注册不能证明通话可用，普通录音也不能替代通话上行验证。

## 来源和许可

- 只参考 ETSI 公开的 [TS 123 040 V18.0.0](https://www.etsi.org/deliver/etsi_ts/123000_123099/123040/18.00.00_60/ts_123040v180000p.pdf) 第 9.1.2.5、9.2.2、9.2.3.6、9.2.3.16、9.2.3.24.1 和 9.2.3.24.8 节，以及 [TS 123 038 V18.0.0](https://www.etsi.org/deliver/etsi_ts/123000_123099/123038/18.00.00_60/ts_123038v180000p.pdf) 第 4、6.1.2.1.1 和 6.2.1 节。WMS 状态见下列 libqmi 的 qmi-enums-wms.h 第 492–503 行。
- MAP 仅参照 Linux v6.18 的 [公开格式](https://github.com/torvalds/linux/blob/v6.18/Documentation/networking/device_drivers/cellular/qualcomm/rmnet.rst#L30-L54)、[聚合](https://github.com/torvalds/linux/blob/v6.18/Documentation/networking/device_drivers/cellular/qualcomm/rmnet.rst#L183-L194)和 [头部字段](https://github.com/torvalds/linux/blob/v6.18/include/linux/if_rmnet.h#L10-L23)，以及下列 libqmi 版本的 qmi-device.h 第 862–887 行与 qmi-service-wda.json 第 226–255 行。IP 字段和最小 MTU 见 RFC 791 第 3.1、3.2 节和 RFC 8200 第 3、5 节。IOKit 使用 Apple [XNU ac9718fb 公共接口](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb1af618d5ce8678d0dc6e8a58f252216f/iokit/IOKit/IOBufferMemoryDescriptor.h#L329-L342)（APSL-2.0）。没有导入这些项目的实现。
- [手机 core 锁版](https://github.com/yzddmr6/oneplus13-macos/blob/c498efb4bbafe668628a8542766c61fc3ac18fcc/pins/core.lock.toml) 指向 [82319bd5 的 QcomQrtr.c 和 QcomQrtr.h](https://github.com/yzddmr6/onepluspad-2pro-macos/tree/82319bd5ccc740282f579674cf08b841c09c13ad/drivers/soc/power/Sm8750Power)。新增传输绑定还复用同目录 QcomGlink.c/h，使用 BSD-2-Clause-Patent。保留目录内的 LICENSE 以及工程 LICENSE。
- [libqmi 1cad4859](https://github.com/linux-mobile-broadband/libqmi/tree/1cad48593c8335b9b18992f97bf5320b110a112a) 的 `src/libqmi-glib/qmi-enums.h` 第 106–138 行、各服务同名枚举头和 `data/qmi-common.json` 定义服务与操作结果。报文依据 `data/qmi-service-*.json` 的 UIM 21–94、766–773、802–808，NAS 750–803、955–966、974–1025、1208–1219，WDS 79–91、950–979、1719–1746、1804–1835、1862–1924（掩码及地址族见 qmi-enums-wds.h 第 60–64、1439–1450 行），WMS 772–798，IMSA 21–95、153–216，VOICE 180–228。注册和通话枚举见 qmi-enums-imsa.h 第 50–87 行、qmi-enums-voice.h 第 62–133 行。嵌套字符串长度依据 `build-aux/qmi-codegen/VariableString.py` 第 69–76 行。libqmi-glib 使用 LGPL-2.1-or-later，命令行工具使用 GPL-2.0-or-later。只参考协议定义。
- [ModemManager 2c0ecd73 的主卡选择](https://github.com/linux-mobile-broadband/ModemManager/blob/2c0ecd73fc024f3f906a38b4490f31bee65b437e/src/mm-modem-helpers-qmi.c#L2953-L2986)使用高字节选槽、低字节选应用。WDS 参数转换和分族查询见同版 `src/mm-bearer-qmi.c` 第 820–998、1048–1068 行。该实现采用 GPL-2.0-or-later。没有导入其实现。
- [Apple configd 585b7f2f](https://github.com/apple-oss-distributions/configd/tree/585b7f2fca293f4642d21d15c5daf187f63c4796/SystemConfiguration.fproj) 采用 APSL-2.0。公开接口见 SCPreferences.h 第 164 行、SCNetworkConfiguration.h 第 395、1082–1127、1251–1262 行、SCDynamicStoreKey.h 第 145–171 行、SCDynamicStore.h 第 315–332 行、SCSchemaDefinitions.h 第 449、1171、1266 行。通过系统框架调用，无源码导入。
- Linux v6.18 的 [SM8750 设备树](https://github.com/torvalds/linux/blob/v6.18/arch/arm64/boot/dts/qcom/sm8750.dtsi#L2099-L2150)以 BSD-3-Clause 发布，通用节点默认禁用，列有单独的 MPSS GLINK。对照 [QRTR](https://github.com/torvalds/linux/blob/v6.18/net/qrtr/af_qrtr.c#L29-L50)、[IPA 兼容表](https://github.com/torvalds/linux/blob/v6.18/drivers/net/ipa/ipa_main.c#L641-L677)、[IPA 原始 IP 接口](https://github.com/torvalds/linux/blob/v6.18/drivers/net/ipa/ipa_modem.c#L221-L242)和 [RMNET](https://github.com/torvalds/linux/blob/v6.18/drivers/net/ethernet/qualcomm/rmnet/rmnet_map_data.c#L295-L354)的 GPL-2.0-only 实现。本版 IPA 表没有 SM8750 条目，未引入或套用其他型号驱动。
