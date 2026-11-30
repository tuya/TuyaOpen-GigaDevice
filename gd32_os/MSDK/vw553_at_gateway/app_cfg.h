/*!
    \file    app_cfg.h
    \brief   GD32VW553 AT gateway configuration for GD32H779
*/

#ifndef _APP_CFG_H_
#define _APP_CFG_H_

#include "platform_def.h"

/* Production image keeps logs, but does not enable cloud/MQTT/OTA demos. */
#define CONFIG_DEBUG_PRINT_ENABLE
#define CONFIG_ATCMD

/* H779 provisioning uses the VW553 BLE data channel and AT command bridge. */
#define CONFIG_BLE_ALWAYS_ENABLE

#define BLE_LIB_MIN                 0       /* peripheral and server only */
#define BLE_LIB_MAX                 1       /* add central and client support */
#define CONFIG_BLE_LIB              BLE_LIB_MAX

/* The LCKFB Type-C connector is wired to UART1 on PB15/PA8 in gateway mode. */
#ifndef LOG_UART
#define LOG_UART                    UART1
#endif

/* H779 AT command/data link. */
#ifndef AT_UART
#define AT_UART                     UART2
#endif

#ifndef AT_UART_BAUDRATE
#define AT_UART_BAUDRATE            115200
#endif

#ifndef DEFAULT_LOG_BAUDRATE
#define DEFAULT_LOG_BAUDRATE        BAUDRATE_115200
#endif

#include "rftest_cfg.h"

#endif /* _APP_CFG_H_ */
