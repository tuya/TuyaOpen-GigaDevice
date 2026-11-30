# TuyaOpen-GigaDevice

GigaDevice Chipset Support for TuyaOpen.

## GD32VW553 AT gateway

LCKFB GD32VW553 作为 H779 无线协处理器的 AT gateway 使用独立应用工程，不再合入
厂商默认 `MSDK/app`，也不再使用临时 SDK、overlay/staging 或手工 patch 顺序作为构建入口。

### Canonical application

```text
platform/GD32/gd32_os/MSDK/vw553_at_gateway
```

构建时通过 MSDK 的 `APP` 机制选择：

```text
APP=vw553_at_gateway
```

厂商默认应用：

```text
platform/GD32/gd32_os/MSDK/app
```

保持原样，不参与 gateway 构建。

### Build

从 `platform/GD32/gd32_os` 执行：

```bash
./cmake_build.sh vw553_at_gateway clean
./cmake_build.sh vw553_at_gateway
```

完成后镜像位于：

```text
platform/GD32/gd32_os/scripts/images/image-all.bin
```

构建信息、实际产物大小和 SHA256 记录在：

```text
platform/GD32/gd32_os/MSDK/vw553_at_gateway/docs/manifest.json
```

### UART assignment

| 用途 | 端口 | 引脚 | 参数 |
|---|---|---|---|
| VW553 LOG UART | UART1 | TX PB15 / RX PA8，板载 Type-C | 115200 8N1 |
| H779 AT link | UART2 | TX PA6 / RX PA7 | 115200 8N1 |
| VW553 ROM ISP | 板载 Type-C / USART0 | 随主机枚举为 `/dev/ttyUSB*` | Desk Buddy 为 115200 8E1 握手，loader 115200 8N1，下载默认 2 Mbaud |

AT UART 必须只承载 AT 协议数据，不能混入 VW553 调试日志。

### Flashing entry

Linux 下使用：

```bash
python3 platform/GD32/platform_flash_bridge.py \
  --device GD32VW553H \
  --port /dev/ttyUSB0 \
  --baud 2000000 \
  --binfile platform/GD32/gd32_os/scripts/images/image-all.bin
```

烧录前必须确认 `/dev/ttyUSB*` 对应的确实是 VW553 Type-C，而不是 H779 或其它 CH340。
LCKFB VW553 通常需要按住 BOOT0、短按 RST，并保持 BOOT0 直到工具输出
`ISP handshake ok`。当前 Linux ISP 工具使用范围擦除和写入，不执行 chip erase 或
mass erase。

完整入口和故障处理见：

- [VW553 AT Gateway application](gd32_os/MSDK/vw553_at_gateway/docs/README.md)
- [VW553 UART ISP flashing](../GD32H77X/docs/vw553-isp-flashing.md)
