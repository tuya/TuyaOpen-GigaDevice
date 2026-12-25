# VW553 AT Gateway

> **这是当前唯一的 canonical VW553 AT gateway 构建入口。**
> 旧 `MSDK/projects/vw553_at_gateway`、`MSDK/app/vw553_at_gateway`、
> overlay/staging、`/tmp` SDK 和手工 `patch -p*` 均不参与当前构建。
> 历史补丁只保留在 `docs/patch-application/` 供追溯。

该应用编译 GD32VW553 **AT 协处理器固件**，供 GD32H779 作为网关主控使用。
应用位于 `MSDK/vw553_at_gateway`，厂商默认应用 `MSDK/app` 保持原样。

## 源码位置

```text
MSDK/vw553_at_gateway/
  CMakeLists.txt
  app_cfg.h
  main.c
  gateway_entry.c
  cmd_shell.c/.h
  ping.c/.h
  rftest_cfg.h
  atcmd/
    atcmd.c/.h
    atcmd_tcpip.c/.h
    atcmd_wifi.c/.h
    atcmd_mqtt.c/.h
  ble/
    atcmd_ble.c
    app_adv_mgr.c/.h
    ble_datatrans_common.h
    ble_datatrans_common_force.h
    ble_compile_force.h
    ble_datatrans_srv.c
  docs/
```

`atcmd_ble.c` 由本工程的 `atcmd/atcmd.c` 引入。`ble_app_profile` 使用本工程
的 `app_adv_mgr.c` 和 `ble_datatrans_srv.c` 替换同名厂商实现，
`atcmd_ble.c` 不单独编译。`ble_compile_force.h` 只用于让厂商 BLE 编译单元
使用本工程的 Tuya UUID 和 UART 配置，不是 overlay/staging 构建层。

## TCP 发送停滞保护

每个 TCP 连接独立记录 lwIP 接收的字节数和累计 ACK。队列首次有数据或
非阻塞发送成功时启动新的计时周期。阻塞时约每秒采样一次，ACK 前进可刷新
5 秒空闲计时。存在未确认数据、非零对端窗口且正在重传时，按剩余 RTO
加两个慢时钟周期留出恢复时间。同一次重传只计算一次，连续 8 秒没有写入
则停止等待并上报 TX_ERROR。没有 TCP 状态可用时按空闲时限处理。

`TXQ_MEM` 的 written 是连接累计写入字节数，grace_until_ms 是相对上次写入
的重传宽限截止偏移。used 是 lwIP 堆已用字节和总容量，other_q 是其他活跃
TCP 连接的发送队列长度之和。其余字段是全局累计失败次数，需对比相邻采样。
pbuf_ram 由 lwIP 堆分配，同一次失败可能同时增加 heap，不能相加。
pbuf_pool 对应 MEMP_PBUF 描述符，tcp_seg 对应 MEMP_TCP_SEG。

网关的单连接发送预算为 5 MSS、最多 10 个 pbuf，减少短写按整段预分配时
对共享堆的占用。多连接仍共享同一个堆，不保证每条连接都有独立保留空间。
SPI 模式下，遇到 TX_ERROR，或主机主动关闭且 AT 队列仍积压、已至少
1 秒没有写入时，使用零 linger 释放该连接未发送及未确认的数据，可能向
对端发送 RST。正常排空的连接继续使用原关闭流程。

## 构建

在 `platform/GD32/gd32_os` 目录执行：

```bash
./cmake_build.sh vw553_at_gateway clean
./cmake_build.sh vw553_at_gateway
```

默认 `VW553_GATEWAY_TRANSPORT=UART`，保持已验收的 UART2 AT 链路。要构建
SPI 候选固件，使用：

```bash
VW553_GATEWAY_TRANSPORT=SPI ./cmake_build.sh vw553_at_gateway clean
VW553_GATEWAY_TRANSPORT=SPI ./cmake_build.sh vw553_at_gateway
```

SPI 版本只替换 AT 硬件 transport，保留现有 AT、TCP/IP、BLE 和二进制字节
语义；不会定义厂商 `CONFIG_ATCMD_SPI`。固定帧格式、HELLO重同步、背压和接线
见 [SPI transport protocol](spi-protocol.md)。H779 与 VW553 的 SPI 联调及
PA0/PA1 板载负载处理仍须在硬件上验证。

CMake 使用：

```text
APP=vw553_at_gateway
```

主要产物：

```text
MSDK/projects/cmake/output/bin/MSDK.elf
MSDK/projects/cmake/output/bin/MSDK.bin
scripts/images/image-all.bin
```

当前构建记录在 `docs/manifest.json`。镜像包含构建时间，因此每次重新构建后
必须更新大小和 SHA256。

## Desk Buddy SPI 固件与 Wi-Fi 省电

在 TuyaOpen 根目录执行以下命令。Linux 主机需要 Bash、CMake、Make、Python 3 和 C 编译器。平台准备脚本安装 Nuclei 2022.04 工具链。网关沿用 SDK 随附的 Wi-Fi、WPA 和 BLE 预编译库。构建无需参考工程的 LP 镜像。

```bash
source ./export.sh
python3 platform/GD32/platform_prepare.py
cd platform/GD32/gd32_os
python3 MSDK/vw553_at_gateway/tests/test_wifi_power.py
VW553_GATEWAY_TRANSPORT=SPI \
VW553_GATEWAY_SPI_CS_ONLY=ON \
VW553_GATEWAY_SPI_DESK_BUDDY_PINS=ON \
VW553_GATEWAY_DIAGNOSTICS=ON \
VW553_GATEWAY_LOG_UART=UART2 \
./cmake_build.sh vw553_at_gateway -j8
sha256sum scripts/images/image-all.bin
```

完整镜像为 `scripts/images/image-all.bin`。构建时会覆盖本地输出。上述 SPI 引脚与日志选项针对 Desk Buddy，省电命令由 SPI 和 UART 网关共用。

| 命令 | 语义 |
| --- | --- |
| `AT+TY553XPS=0,0` | 关闭 STA 省电并将监听间隔复位为 0。进入 STA 后主控应主动发送。 |
| `AT+TY553XPS=2,N` | 按流量动态省电，N 为 1 到 10 的十进制整数，单位为信标周期。不会修改路由器的 DTIM。 |
| `AT+TY553XPS?` | 返回 `+TY553XPS:模式,间隔` 和 `OK`。查询值表示网关最后确认的策略，初值为 0,0。无法通过该命令测量射频实际休眠时间。 |

[命令处理](../atcmd/atcmd_wifi.c)使用 SDK 的 `wifi_netlink_ps_mode_set` 和 `wifi_netlink_listen_interval_set`。两步都成功才回复 `OK`。参数错误不修改策略。调用失败时尝试恢复 0,0 并回复 `ERROR`，恢复也失败时查询保留上次确认值，主控应重新下发。STA 重建后应重新设置策略。

上板后依次验证 0,0 → 2,1 → 2,3 → 0,0，每步核对查询回包、MQTT 连接与下行延迟。功耗需在相同屏幕亮度、网络负载和供电条件下独立测量。

## 配置

| 功能 | 配置 |
|---|---|
| 角色 | H779 AT gateway |
| BLE | 启用，保留 H779 配网数据通道 |
| AT UART | UART2，TX PA6，RX PA7，115200 |
| LOG UART | UART1，TX PB15，RX PA8，115200 |
| 默认传输 | UART；可用 `VW553_GATEWAY_TRANSPORT=SPI` 构建 SPI 候选 |
| 芯片 | GD32VW553HMQ6 |

## On-demand receive result

`AT+CIPRECVDATA=<fd>,<recv_len>` uses three unambiguous outcomes:

| 模块响应 | 含义 |
|---|---|
| `+CIPRECVDATA:<fd>,<len>:` followed by `OK` | 返回了 `len` 字节数据 |
| `OK` without a `+CIPRECVDATA` frame | 当前暂时无数据；socket 保持有效 |
| `ERROR` | 真正的接收错误；如同时产生 CLOSE 事件，则表示 socket 已关闭 |

瞬时的 `EAGAIN/EWOULDBLOCK/ENOMEM/ENOBUFS/EINTR` 不得再以 `ERROR` 表示，否则主机无法区分空队列和断链。

`ENOTCONN`、TCP `recv()==0` 是终止状态，必须触发 close event 并回收
socket，不能伪装成“暂时无数据”。UDP 零长度报文仍按可重试的空队列处理。

## Socket receive worker lifecycle

`Cip Rcv` 是 AT 会话级常驻 worker，不随最后一个客户端 socket 的关闭而
销毁。`CIPMUX=1` 下 `AT+CIPCLOSE=<con_id>` 只设置该 socket 的
`stop_flag`，由 worker 完成回收；只有 `AT+RST`、模块复位或显式关闭全部
socket 才设置 `cip_task_terminate`。这样可以避免每次 DNS/短连接请求都
创建和销毁接收任务，防止 `select`/RXREADY 在任务切换窗口丢失。

## H779 接线

```text
VW553 UART2_TX PA6  -> H779 UART_RX
VW553 UART2_RX PA7  <- H779 UART_TX
VW553 GND           -- H779 GND
```

AT 链路必须只承载 AT 协议数据，不得把 VW553 调试文本输出到 UART2。
VW553 日志通过 UART1 PB15/PA8 输出。

所有 AT 输出必须经过 `at_hw_send()` 或 `at_hw_send_frame()`。TCP/UDP `+IPD`
由 `cip_send_ipd_atomic()` 用一个 fragment 序列、一次 TX 锁发送，不能把
header、二进制 payload、`\r\nOK\r\n` 拆成多个独立发送事务。TX 锁只覆盖 UART
字节发送，不等待 `SEND OK`、`OK` 或其他 AT 响应。

发送原子性源码回归测试：

```bash
cd platform/GD32
python3 gd32_os/MSDK/vw553_at_gateway/tests/test_at_tx_atomic.py
```

烧录 VW553 时使用板载 Type-C/USART0 进入 ROM ISP；烧录期间不要连接
H779 的 UART/RST/BOOT0 杜邦线。

## 补丁记录

V1.0.3f/V1.0.3g 的补丁应用和冲突处理记录保存在：

```text
MSDK/vw553_at_gateway/docs/patch-application/
```

这些记录仅用于追溯，不参与构建。
