# VW553 patch application record

> **历史补丁应用记录，不是当前构建步骤。**
> 当前 VW553 AT gateway canonical 构建入口见
> [`../README.md`](../README.md)；下文的 `patch -p*`、临时 SDK 和旧源码路径仅用于追溯。

- Base patch: applied in a clean `/tmp` copy of GD32VW55x_RELEASE_V1.0.3f with
  `patch -p6`.
- The runtime SDK under `platform/GD32/gd32_os` is V1.0.3g. The base patch was
  not directly applicable there; the raw dry-run failure is retained.
- Tuya BLE v1 patch: its UUID and BLE connection/disconnection changes were
  already present after the base patch. Applying it again conflicts on those
  overlapping hunks. The normalized retry log is retained.
- The gateway-owned application sources therefore keep the base-patch result
  and the equivalent BLE v1 changes: 0x1910/0x2B11/0x2B10 definitions, 16-bit BLE send length,
  `+TY553XBLE:CONN`, and `+TY553XBLE:DISC`.
- Compatibility adaptations for V1.0.3g remove the unused SPI/`WIFIBRIDGE`
  path, keep `net_iperf.h` conditional, align `at_hw_dma_receive` with the
  current declaration, and remove all `TY553XDBG` output.
