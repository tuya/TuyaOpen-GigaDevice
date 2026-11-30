/*!
    \file    gateway_entry.c
    \brief   Entry shim for the AT-only VW553 gateway image.

    The vendor MSDK app main() creates a user task after Wi-Fi/BLE and expects
    tuya_app_main() from the TuyaOpen standalone application.  The AT gateway
    has no TuyaOpen application, so it only needs this empty entry point.
*/

#include "app_cfg.h"
#include "gd32vw55x.h"
#include "uart.h"

#if !defined(CONFIG_ATCMD)
#error "VW553 AT gateway requires CONFIG_ATCMD"
#endif

#if !defined(LOG_UART)
#error "VW553 AT gateway requires a configured LOG_UART"
#endif

#if !defined(AT_UART)
#error "VW553 AT gateway requires AT_UART=UART2"
#endif

typedef char vw553_log_uart_supported[((LOG_UART == UART1) || (LOG_UART == UART2)) ? 1 : -1];
#if !defined(VW553_GATEWAY_SPI)
typedef char vw553_log_and_at_uart_must_differ[(LOG_UART != AT_UART) ? 1 : -1];
#endif
typedef char vw553_at_uart_must_be_uart2[(AT_UART == UART2) ? 1 : -1];
typedef char vw553_at_baud_must_be_115200[(AT_UART_BAUDRATE == 115200) ? 1 : -1];
typedef char vw553_log_baud_must_be_115200[(DEFAULT_LOG_BAUDRATE == 115200) ? 1 : -1];

void tuya_app_main(void)
{
    /* AT command, Wi-Fi and BLE services are started by MSDK application_init(). */
}
