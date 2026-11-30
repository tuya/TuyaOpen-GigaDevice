/*!
    \file    atcmd.c
    \brief   AT command for GD32VW55x SDK

    \version 2023-07-20, V1.0.0, firmware for GD32VW55x
*/

/*
    Copyright (c) 2023, GigaDevice Semiconductor Inc.

    Redistribution and use in source and binary forms, with or without modification,
are permitted provided that the following conditions are met:

    1. Redistributions of source code must retain the above copyright notice, this
       list of conditions and the following disclaimer.
    2. Redistributions in binary form must reproduce the above copyright notice,
       this list of conditions and the following disclaimer in the documentation
       and/or other materials provided with the distribution.
    3. Neither the name of the copyright holder nor the names of its contributors
       may be used to endorse or promote products derived from this software without
       specific prior written permission.

    THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT,
INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY
OF SUCH DAMAGE.
*/

#include "version.h"
#include "_build_date.h"
#include "app_cfg.h"
#include "wlan_config.h"
#include "build_config.h"
#include "gd32vw55x.h"
#include "lwip/igmp.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "wifi_vif.h"
#include "wifi_net_ip.h"
#include "wifi_management.h"
#include "wifi_export.h"
#include "wifi_init.h"
#include "cmd_shell.h"
#include "dbg_print.h"
#include "uart.h"
#include "uart_config.h"
#if defined(CONFIG_ATCMD_SPI) || defined(VW553_GATEWAY_SPI)
#include "spi.h"
#endif
#ifdef VW553_GATEWAY_SPI
#include "gateway_spi_transport.h"
#endif
#ifdef CONFIG_FATFS_SUPPORT
#include "fatfs.h"
#endif
#include "ping.h"
#ifdef CONFIG_IPERF_TEST
#include "net_iperf.h"
#endif
#include "log_uart.h"
#include "wakelock.h"
#include "atcmd.h"
#include "atcmd_wifi.h"
#include "atcmd_tcpip.h"
#ifdef CONFIG_SNTP
#include "sntp_api.h"
#endif
#ifdef CONFIG_MQTT
#include "atcmd_mqtt.h"
#endif
#ifdef CONFIG_ATCMD_HTTP_CLIENT
#include "atcmd_httpc.h"
#endif
#ifdef CONFIG_TINY_WEBSOCKETS
#include "tinyws.h"
#endif
#ifdef CONFIG_AZURE_IOT_SUPPORT
#include "atcmd_azure.h"
#endif
#ifdef CONFIG_SOFTAP_PROVISIONING
#include "wifi_softap_provisioning.h"
#endif
#ifdef CONFIG_WIFI_AP_RDU_SERVER
#include "wifi_ap_rdu_server.h"
#endif

#ifdef CFG_BLE_SUPPORT
#include "ble_config.h"
#include "ble_app_config.h"

#include "ble_init.h"
#include "ble_gatts.h"
#include "ble_gattc.h"
#include "ble_datatrans_srv.h"
#include "ble_datatrans_cli.h"
#include "app_dev_mgr.h"
#include "ble_adv.h"
#include "ble_scan.h"
#include "ble_error.h"
#include "app_adv_mgr.h"
#include "app_conn_mgr.h"
#include "app_adapter_mgr.h"
#include "app_per_sync_mgr.h"
#include "app_scan_mgr.h"
#include "ble_scan.h"
#include "ble_adapter.h"
#include "ble_gattc_co.h"
#include "app_sec_mgr.h"
#include "ble_export.h"
#ifdef CFG_WLAN_SUPPORT
#include "app_blue_courier_link.h"
#endif
#endif
#include "config_gdm32.h"

#ifdef CONFIG_ATCMD
uart_config_t at_uart_conf = {
    .usart_periph = AT_UART,
    .baudrate = AT_UART_BAUDRATE,
    .databits = USART_WL_8BIT,
    .stopbits = USART_STB_1BIT,
    .parity = USART_PM_NONE,
    .flow_ctrl = (USART_CTS_DISABLE | USART_RTS_DISABLE)
};

static char at_hw_rx_buf[AT_HW_RX_BUF_SIZE];
static volatile uint16_t at_hw_rx_buf_idx = 0;
static os_sema_t at_hw_tx_sema = NULL;
static os_sema_t at_hw_dma_sema = NULL;
static os_sema_t at_ble_async_sema = NULL;
static volatile uint8_t at_cmd_received = 0;
static uint8_t at_task_exit = 0;
static const struct atcmd_entry atcmd_table[];

#ifdef VW553_GATEWAY_SPI
#define AT_SPI_PENDING_RX_CAPACITY 8192U
static uint8_t at_spi_pending_rx[AT_SPI_PENDING_RX_CAPACITY];
static size_t at_spi_pending_head;
static size_t at_spi_pending_used;

static void at_rx_consume_byte(uint8_t ch)
{
    if (ch == '\0') {
        return;
    }
    if (ch >= 0x20U) {
        at_hw_rx_buf[at_hw_rx_buf_idx++] = (char)ch;
        if (at_hw_rx_buf_idx >= AT_HW_RX_BUF_SIZE) {
            at_hw_rx_buf_idx = 0;
        }
    } else if (ch == '\r') {
        at_hw_rx_buf[at_hw_rx_buf_idx] = '\0';
        if (at_hw_rx_buf_idx > 0) {
            at_cmd_received = 1;
        }
    } else if (ch == '\b' && at_hw_rx_buf_idx > 0) {
        at_hw_rx_buf[--at_hw_rx_buf_idx] = '\0';
    }
}

static int at_spi_rx_can_accept(size_t len)
{
    int result;
    sys_enter_critical();
    if (at_cmd_received) {
        result = (len <= AT_SPI_PENDING_RX_CAPACITY - at_spi_pending_used);
    } else {
        size_t command_room = (AT_HW_RX_BUF_SIZE - 1U) - at_hw_rx_buf_idx;
        result = (len <= command_room + AT_SPI_PENDING_RX_CAPACITY - at_spi_pending_used);
    }
    sys_exit_critical();
    return result;
}

static void at_spi_rx_bytes(const uint8_t *data, size_t len)
{
    size_t i;
    sys_enter_critical();
    for (i = 0; i < len; ++i) {
        if (at_cmd_received) {
            size_t tail = (at_spi_pending_head + at_spi_pending_used) % AT_SPI_PENDING_RX_CAPACITY;
            at_spi_pending_rx[tail] = data[i];
            at_spi_pending_used++;
        } else {
            at_rx_consume_byte(data[i]);
        }
    }
    sys_exit_critical();
}

static void at_spi_rx_reset(void)
{
    sys_enter_critical();
    memset(at_hw_rx_buf, 0, sizeof(at_hw_rx_buf));
    at_hw_rx_buf_idx = 0;
    at_cmd_received = 0;
    at_spi_pending_head = 0;
    at_spi_pending_used = 0;
    sys_exit_critical();
}

static void at_spi_rx_pending_drain(void)
{
    sys_enter_critical();
    while (at_spi_pending_used != 0 && !at_cmd_received) {
        uint8_t ch = at_spi_pending_rx[at_spi_pending_head];
        at_spi_pending_head = (at_spi_pending_head + 1U) % AT_SPI_PENDING_RX_CAPACITY;
        at_spi_pending_used--;
        at_rx_consume_byte(ch);
    }
    sys_exit_critical();
}
#endif

int at_hw_dma_receive(uint32_t address, uint32_t num);

#ifdef CONFIG_ATCMD_SPI
struct spi_manager_s spi_manager;
void at_spi_rcv_atcmd_config(bool from_isr);
static void at_spi_dma_receive_config(void);
static void at_spi_irq_receive_config(void);
static void at_spi_dma_receive_start(uint32_t address, uint32_t num);
static void at_spi_dma_receive_stop(void);
static void at_spi_dma_send_stop();

bool at_spi_rx_is_ongoing(void);
#else
static void at_uart_rx_irq_hdl(uint32_t usart_periph);
static void at_uart_init(void);
static void at_uart_send_raw(const char *data, int size);
static void at_uart_dma_receive(uint32_t address, uint32_t num);

static void at_uart_dma_receive_config(void);
static void at_uart_irq_receive_config(void);
static void at_uart_dma_receive_start(uint32_t address_0, uint32_t address_1, uint32_t num);
static void at_uart_dma_receive_stop(void);
static bool at_uart_rx_is_ongoing(void);
#endif
static void at_hw_dma_receive_config(void);
static void at_hw_irq_receive_config(void);
static void at_hw_dma_receive_start(uint32_t address_0, uint32_t address_1, uint32_t num);
static void at_hw_dma_receive_stop(void);
int at_hw_dma_receive_with_prompt(uint32_t address, uint32_t num, char *prompt, int prompt_size);
static void at_hw_fill_rx_buf(char *p, uint8_t len);


/*!
    \brief      convert command to serial port configuration parameters
    \param[in]  cmd: serial port configuration parameters included in the command
    \param[out] gd: serial port configuration parameters
    \retval     none
*/
static void uart_param_at2gd(uart_config_t *cmd, uart_config_t *gd)
{
    gd->baudrate = cmd->baudrate;
    if (cmd->databits == 8)
        gd->databits = USART_WL_8BIT;
    else
        gd->databits = USART_WL_9BIT;

    if (cmd->stopbits == 0)
        gd->stopbits = USART_STB_0_5BIT;
    else if (cmd->stopbits == 1)
        gd->stopbits = USART_STB_1BIT;
    else if (cmd->stopbits == 2)
        gd->stopbits = USART_STB_1_5BIT;
    else
        gd->stopbits = USART_STB_2BIT;

    if (cmd->parity == 0)
        gd->parity = USART_PM_NONE;
    else if (cmd->parity == 1)
        gd->parity = USART_PM_ODD;
    else
        gd->parity = USART_PM_EVEN;

    if (cmd->flow_ctrl == 0)
        gd->flow_ctrl = 0;
    else if (cmd->flow_ctrl == 1)
        gd->flow_ctrl = USART_RTS_ENABLE;
    else if (cmd->flow_ctrl == 2)
        gd->flow_ctrl = USART_CTS_ENABLE;
    else
        gd->flow_ctrl = (USART_CTS_ENABLE | USART_RTS_ENABLE);
}

/*!
    \brief      convert serial port configuration parameters to command
    \param[in]  gd: serial port configuration parameters
    \param[out] cmd: serial port configuration parameters included in the command
    \retval     none
*/
static void uart_param_gd2at(uart_config_t *gd, uart_config_t *cmd)
{
    cmd->baudrate = gd->baudrate;
    if (gd->databits == USART_WL_8BIT)
        cmd->databits = 8;
    else
        cmd->databits = 9;
    if (gd->stopbits == USART_STB_0_5BIT)
        cmd->stopbits = 0;
    else if (gd->stopbits == USART_STB_1BIT)
        cmd->stopbits = 1;
    else if (gd->stopbits == USART_STB_1_5BIT)
        cmd->stopbits = 2;
    else
        cmd->stopbits = 3;
    if (gd->parity == USART_PM_NONE)
        cmd->parity = 0;
    else if (gd->parity == USART_PM_ODD)
        cmd->parity = 1;
    else
        cmd->parity = 2;
    cmd->flow_ctrl = 0;
    if ((gd->flow_ctrl & USART_RTS_ENABLE) == USART_RTS_ENABLE)
        cmd->flow_ctrl |= BIT(0);
    if ((gd->flow_ctrl & USART_CTS_ENABLE) == USART_CTS_ENABLE)
        cmd->flow_ctrl |= BIT(1);
}

int at_print(const char *format, ...)
{
    int ret;
    va_list args;

    va_start(args, format);
#ifdef VW553_GATEWAY_SPI
    {
        char output[512];
        ret = vsnprintf(output, sizeof(output), format, args);
        if (ret > 0) {
            size_t len = (size_t)ret;
            if (len >= sizeof(output)) {
                len = sizeof(output) - 1U;
            }
            gateway_spi_transport_write((const uint8_t *)output, len);
        }
    }
#else
    ret = print((void *)at_uart_conf.usart_periph, format, args, 0);
#endif
    va_end(args);

    return ret;
}

/*!
    \brief      parse string
    \param[in]  param: pointer to a string waiting to be parsed
    \param[out] none
    \retval     none
*/
char *at_string_parse(char *param)
{
    char *find = strchr(param, AT_QUOTE);
    char *head = NULL, *ptr, *tail = NULL;

    if (find == NULL)
        return NULL;
    head = ptr = ++find;
    while (1) {
        find = strchr(ptr, AT_QUOTE);
        if (find == NULL)
            break;
        else
            tail = find;
        ptr = find + 1;
    }
    if (tail != NULL)
        *tail = '\0';
    else
        return NULL;
    if (*head == '\0')
        head = NULL;
    return head;
}

/*!
    \brief      test AT command mode
    \param[in]  argc: number of parameters
    \param[in]  argv: the pointer to the array that holds the parameters
    \param[out] none
    \retval     none
*/
void at_entry(int argc, char **argv)
{
    AT_RSP_DIRECT("OK\r\n", 4);
}

/*!
    \brief      the AT command reset system
    \param[in]  argc: number of parameters
    \param[in]  argv: the pointer to the array that holds the parameters
    \param[out] none
    \retval     none
*/
static void at_reset(int argc, char **argv)
{
    AT_RSP_DIRECT("OK\r\n", 4);
#ifdef VW553_GATEWAY_SPI
    gateway_spi_transport_wait_idle(GW_SPI_WAIT_MS);
#elif defined(CONFIG_ATCMD_SPI)
    spi_tx_idle_wait();
#else
    uart_tx_idle_wait(at_uart_conf.usart_periph);
#endif
    rcu_deinit();
    SysTimer_SoftwareReset();
}

/*!
    \brief      the AT command show version of the software
    \param[in]  argc: number of parameters
    \param[in]  argv: the pointer to the array that holds the parameters
    \param[out] none
    \retval     none
*/
static void at_version(int argc, char **argv)
{
    AT_RSP_START(256);
    AT_RSP("==================================\r\n");
    AT_RSP("SDK revsion: %s\r\n", WIFI_GIT_REVISION);
    AT_RSP("SDK Build date: %s\r\n", SDK_BUILD_DATE);
    AT_RSP("Image Version: %s%x.%x.%x.%03x\r\n",
        RE_CUSTOMER_NAME,
        (RE_IMG_VERSION >> 28),
        (RE_IMG_VERSION >> 20) & 0xFF,
        (RE_IMG_VERSION >> 12) & 0xFF,
        RE_IMG_VERSION & 0xFFF);
    AT_RSP_OK();
}

/*!
    \brief      the AT command show all of the tasks
    \param[in]  argc: number of parameters
    \param[in]  argv: the pointer to the array that holds the parameters
    \param[out] none
    \retval     none
*/
static void at_task(int argc, char **argv)
{
    AT_RSP_START(1024);
    sys_task_list(rsp_buf);
    rsp_buf_idx += strlen(rsp_buf);
    AT_RSP_OK();
}

/*!
    \brief      the AT command show heap usage
    \param[in]  argc: number of parameters
    \param[in]  argv: the pointer to the array that holds the parameters
    \param[out] none
    \retval     none
*/
static void at_heap(int argc, char **argv)
{
    uint32_t free_sram = sys_free_heap_size();

    AT_RSP_START(256);
    AT_RSP("==================================\r\n");
    AT_RSP("Total free heap size = %d\r\n", free_sram);
    AT_RSP("Total min free heap size = %d\r\n", sys_min_free_heap_size());
    AT_RSP_OK();
}

/*!
    \brief      the AT command show system ram usage
    \param[in]  argc: number of parameters
    \param[in]  argv: the pointer to the array that holds the parameters
    \param[out] none
    \retval     none
*/
static void at_sysram(int argc, char **argv)
{
    uint32_t free_sram = sys_free_heap_size();

    AT_RSP_START(256);
    AT_RSP("==================================\r\n");
    AT_RSP("Free SRAM size = %u\r\n", free_sram);
    AT_RSP_OK();
}

#ifndef CONFIG_ATCMD_SPI
/*!
    \brief      the AT command show the configuration of log usart or conifgurate log usart
    \param[in]  argc: number of parameters
    \param[in]  argv: the pointer to the array that holds the parameters
    \param[out] none
    \retval     none
*/
static void at_uart(int argc, char **argv)
{
    uart_config_t cmd;
    AT_RSP_START(256);
    if (argc == 1) {
        if (argv[0][strlen(argv[0]) - 1] == AT_QUESTION) {
            uart_param_gd2at(&at_uart_conf, &cmd);
            AT_RSP("+UART: %d, %d, %d, %d, %d\r\n",
                cmd.baudrate, cmd.databits, cmd.stopbits, cmd.parity, cmd.flow_ctrl);
        } else {
            goto Error;
        }
    } else if (argc == 2) {
        if (argv[1][0] == AT_QUESTION)
            goto Usage;
        else
            goto Error;
    } else if (argc == 6) {
        char *endptr = NULL;
        cmd.baudrate = (uint32_t)strtoul((const char *)argv[1], &endptr, 10);
        if (*endptr != '\0') {
            goto Error;
        }
        cmd.databits = (uint32_t)strtoul((const char *)argv[2], &endptr, 10);
        if (*endptr != '\0') {
            goto Error;
        }
        cmd.stopbits = (uint32_t)strtoul((const char *)argv[3], &endptr, 10);
        if (*endptr != '\0') {
            goto Error;
        }
        cmd.parity = (uint32_t)strtoul((const char *)argv[4], &endptr, 10);
        if (*endptr != '\0') {
            goto Error;
        }
        cmd.flow_ctrl = (uint32_t)strtoul((const char *)argv[5], &endptr, 10);
        if (*endptr != '\0') {
            goto Error;
        }
        if ((cmd.databits != 8 && cmd.databits != 9)
            || (cmd.stopbits > 3) || (cmd.parity > 2) || (cmd.flow_ctrl > 3))
            goto Error;

        uart_param_at2gd(&cmd, &at_uart_conf);
        at_uart_init();
    } else {
        goto Error;
    }

    AT_RSP_OK();
    return;

Error:
    AT_RSP_ERR();
    return;

Usage:
    AT_RSP("+UART=<baudrate>,<databits>,<stopbits>,<parity>,<flow control>\r\n");
    AT_RSP_OK();
    return;
}
#endif

#ifdef CONFIG_FATFS_SUPPORT
/*!
    \brief      write file
    \param[in]  path: pointer to file path
    \param[in]  offset: file offset address to write
    \param[in]  length: data length
    \param[out] none
    \retval     the result of operation
*/
static int at_fatfs_write(char *path, uint32_t offset, uint32_t length)
{
    char *write_buf = NULL;
    int res;

    write_buf = sys_malloc(length);
    if (NULL == write_buf) {
        AT_TRACE("Allocate write buffer failed (len = %u).\r\n", length);
        return -1;
    }

    AT_RSP_DIRECT(">\r\n", 3);

    // Block here to wait dma receive done
    at_hw_dma_receive((uint32_t)write_buf, length);
    res = fatfs_write_at_offset(path, offset, (uint8_t *)write_buf, length);

    sys_mfree(write_buf);
    return res;
}

/*!
    \brief      scan an dir and print all files or dir path under it
    \param[in]  path:pointer to dir path
    \param[out] none
    \retval     FRESULT: fatfs operation results
*/
int at_scan_dir(char* path)
{
    int res = FR_OK;
    DIR dir;
    UINT i;
    static FILINFO fno;

    res = f_opendir(&dir, path);
    if (res != FR_OK)
        return res;

    for (;;) {
        res = f_readdir(&dir, &fno);
        if (res != FR_OK || fno.fname[0] == 0)
            break;

        AT_RSP_START(1024);
        if (fno.fattrib & AM_DIR) {
            AT_RSP("DIR: %s/%s\r\n", path, fno.fname);
            AT_RSP_IMMEDIATE();
            i = strlen(path);
            snprintf(&path[i], (strlen(fno.fname) + 2), "/%s", fno.fname);
            res = at_scan_dir(path);
            if (res != FR_OK)
                break;
            path[i] = 0;
        } else {
            AT_RSP("FILE: %s/%s %dBytes\r\n", path, fno.fname, fno.fsize);
            AT_RSP_IMMEDIATE();
        }
        AT_RSP_FREE();
    }
    res = f_closedir(&dir);
    return res;
}

/*!
    \brief      the AT command operate a file system
    \param[in]  argc: number of parameters
    \param[in]  argv: the pointer to the array that holds the parameters
    \param[out] none
    \retval     none
*/
static void at_fs(int argc, char **argv)
{
    int type, opt, res;
    uint32_t file_len = 0, offset = 0, length = 0;
    char *path;
    char *endptr = NULL;

    AT_RSP_START(128);
    if (argc == 2) {
        if (argv[1][0] == AT_QUESTION) {
            goto Usage;
        } else {
            goto Error;
        }
    } else if (argc >= 4 && argc <= 6) {
        FATFS *fs = fatfs_get_fs();
        if ((fs == NULL) || (fs->fs_type == 0)) {
            MKFS_PARM fatfs_opt = {
                .fmt = FM_FAT,
                .n_fat = 1,
                .align = 0,
                .n_root = 0,
                .au_size = FATFS_SECTOR_SIZE,
            };
            if (!fatfs_mk_mount(&fatfs_opt)) {
                goto Error;
            }
        }
        type = (uint32_t)strtoul((const char *)argv[1], &endptr, 10);
        if ((*endptr != '\0') || (type != 0)) {
            goto Error;
        }
        opt = (uint32_t)strtoul((const char *)argv[2], &endptr, 10);
        if ((*endptr != '\0') || (opt < 0) || (opt > 4)) {
            goto Error;
        }
        path = at_string_parse(argv[3]);
        if (path == NULL) {
            goto Error;
        }
        if (argc == 6) {
            offset = (uint32_t)strtoul((const char *)argv[4], &endptr, 10);
            if ((*endptr != '\0')) {
                goto Error;
            }
            length = (uint32_t)strtoul((const char *)argv[5], &endptr, 10);
            if ((*endptr != '\0')) {
                goto Error;
            }
        }
        switch (opt) {
        case FATFS_DELETE:
            res = fatfs_delete(path);
            if (res != FR_OK) {
                goto Error;
            }
            break;
        case FATFS_WRITE:
            if (argc < 6) {
                goto Error;
            } else {
                file_len = file_size(path);
                offset = offset < file_len ? offset : file_len;
                res = at_fatfs_write(path, offset, length);
                if(res != FR_OK){
                    goto Error;
                }
            }
            break;
        case FATFS_READ:
            if (argc < 6) {
                goto Error;
            } else {
                uint8_t *read_buf = NULL;
                uint32_t read_len = 0;
                file_len = file_size(path);
                if (file_len && (offset < file_len)) {
                    if (length) {
                        read_buf = (uint8_t *)sys_malloc(length + 1);
                        if (read_buf == NULL) {
                            goto Error;
                        }
                        read_len = fatfs_read(path, read_buf, length, offset);
                        if (read_len) {
                            read_buf[read_len] = '\0';
                            AT_RSP_START(128 + read_len)
                            AT_RSP("FATFS: read %dBytes, content:\r\n", read_len);
                            AT_RSP("%s\r\n", (char *)read_buf);
                            AT_RSP_IMMEDIATE();
                            AT_RSP_FREE();
                        } else {
                            sys_mfree(read_buf);
                            goto Error;
                        }
                        sys_mfree(read_buf);
                    }
                }
            }
            break;
        case FATFS_FILE_SIZE:
            file_len = file_size(path);
            AT_RSP("%dBytes\r\n", file_len);
            break;
        case FATFS_SHOW:
            if ((strlen(path) == 1) && (path[0] == '.')) {
                res = fatfs_show(NULL, 1);
            } else {
                res = fatfs_show(path, 0);
            }
            if (res != FR_OK) {
                goto Error;
            }
            break;
        default:
            break;
        }
    } else {
        goto Error;
    }
    AT_RSP_OK();
    return;

Error:
    AT_RSP_ERR();
    return;

Usage:
    AT_RSP("+FS=<type:0>,<operation:0-4>,<filename>,[offset],[length]\r\n");
    AT_RSP_OK();
    return;
}

/*!
    \brief      the AT command mount or unmount a file system
    \param[in]  argc: number of parameters
    \param[in]  argv: the pointer to the array that holds the parameters
    \param[out] none
    \retval     none
*/
static void at_fsmount(int argc, char **argv)
{
    int mount, res;
    char *endptr = NULL;

    AT_RSP_START(128);
    if (argc == 2) {
        if (argv[1][0] == AT_QUESTION) {
            goto Usage;
        } else {
            mount = (uint32_t)strtoul((const char *)argv[1], &endptr, 10);
            if ((*endptr != '\0') || (mount < 0) || (mount > 1)) {
                goto Error;
            }
            FATFS *fs = fatfs_get_fs();
            if (mount) {
                if ((fs == NULL) || (fs->fs_type == 0)) {
                    MKFS_PARM fatfs_opt = {
                        .fmt = FM_FAT,
                        .n_fat = 1,
                        .align = 0,
                        .n_root = 0,
                        .au_size = FATFS_SECTOR_SIZE,
                    };
                    if (!fatfs_mk_mount(&fatfs_opt)) {
                        goto Error;
                    }
                }
            } else {
                if ((fs != NULL) && (fs->fs_type != 0)) {
                    if (!fatfs_unmount()) {
                        goto Error;
                    }
                }
            }
        }
    } else {
        goto Error;
    }
    AT_RSP_OK();
    return;

Error:
    AT_RSP_ERR();
    return;

Usage:
    AT_RSP("+FSMOUNT=<mount>\r\n");
    AT_RSP_OK();
    return;
}
#endif

/*!
    \brief      the AT command show AT command list
    \param[in]  argc: number of parameters
    \param[in]  argv: the pointer to the array that holds the parameters
    \param[out] none
    \retval     none
*/
static void at_help(int argc, char **argv)
{
    int i;
    AT_RSP_START(2048);
    AT_RSP("\rAT COMMAND LIST:\r\n");
    AT_RSP("==============================\r\n");

    for (i = 0; atcmd_table[i].exec != NULL; i++) {
        AT_RSP("    %s\r\n", atcmd_table[i].name);
    }
    AT_RSP("\r\n");
    AT_RSP_OK();
}

#include "atcmd_tcpip.c"
#include "atcmd_wifi.c"
#ifdef CONFIG_MQTT
#include "atcmd_mqtt.c"
#endif
#ifdef CONFIG_ATCMD_HTTP_CLIENT
#include "atcmd_httpc.c"
#endif

#ifdef CFG_BLE_SUPPORT
#include "../ble/atcmd_ble.c"
#endif
#ifdef CONFIG_AZURE_F527_DEMO_SUPPORT
#ifndef CONFIG_ATCMD_SPI
#include "atcmd_azure.c"
#endif
#endif

#ifdef CONFIG_ATCMD_OTA_DEMO
#include "atcmd_ota_demo.c"
#endif

#ifdef CONFIG_WIFI_AP_RDU_SERVER
uint16_t convert_slash_rn_to_newline(char *dst, const char *src, int max_len)
{
    int i = 0, j = 0;
    while (src[i] != '\0' && j < max_len - 1) {
        if (src[i] == '\\' && src[i+1] == 'r' && src[i+2] == '\\' && src[i+3] == 'n') {
            dst[j++] = '\r';
            dst[j++] = '\n';
            i += 4;
        } else if (src[i] == '\\' && src[i+1] == 'n') {
            dst[j++] = '\n';
            i += 2;
        } else if (src[i] == '\\' && src[i+1] == 'r') {
            dst[j++] = '\r';
            i += 2;
        } else {
            dst[j++] = src[i++];
        }
    }
    dst[j++] = '\0';
    return j;
}
#ifndef CONFIG_ATCMD_SPI
void at_send_http_to_app(int argc, char **argv)
{
    char *endptr = NULL;
    char *ip = NULL;
    uint16_t port = 0;
    char *http_pkt_tmp = NULL;
    uint16_t http_pkt_tmp_len = 0;
    char *http_pkt = NULL;
    uint16_t http_pkt_len = 0;

    AT_RSP_START(128);

    if (argc == 2 && argv[1][0] == AT_QUESTION) {
        goto Usage;
    }

    if (argc != 5) {
        AT_TRACE("invalid argc %d\r\n", argc);
        goto Error;
    }

    ip = at_string_parse(argv[1]);
    if (ip == NULL) {
        AT_TRACE("ip is NULL\r\n");
        goto Error;
    }

    AT_TRACE("[ATCMD] argv[2]='%s'\r\n", argv[2]);
    port = (uint16_t)strtoul((const char *)argv[2], &endptr, 10);
    AT_TRACE("[ATCMD] Parsed port=%u\r\n", port);
    if (port < 1024 || port > 65535) {
        AT_TRACE("invalid port %d\r\n", port);
        goto Error;
    }

    http_pkt_len = (uint16_t)strtoul((const char *)argv[3], &endptr, 10);

    http_pkt_tmp = at_string_parse(argv[4]);
    if (http_pkt_tmp == NULL) {
        AT_TRACE("http_pkt_tmp is NULL\r\n");
        goto Error;
    }

    http_pkt_tmp_len = strlen(http_pkt_tmp);
    http_pkt_len = (http_pkt_len > http_pkt_tmp_len ? http_pkt_len : http_pkt_tmp_len);

    AT_TRACE("ip: %s, port: %d, http_pkt_len: %d\r\n", ip, port, http_pkt_len);

    http_pkt = (char *)sys_malloc(http_pkt_len + 1);
    if (http_pkt == NULL) {
        AT_TRACE("sys_malloc for http_pkt fail.\r\n");
        goto Error;
    }
    // sys_memcpy(http_pkt, http_pkt_tmp, http_pkt_len);
    // http_pkt[http_pkt_len] = '\0';

    http_pkt_len = convert_slash_rn_to_newline(http_pkt, http_pkt_tmp, http_pkt_len + 1);

    AT_TRACE("http_pkt_len: %d, http_pkt: %s\r\n", http_pkt_len, http_pkt);
    AT_TRACE("[ATCMD] >>> Calling wifi_handle_data_from_io: IP=%s, PORT=%u, LEN=%d\r\n",
             ip, port, http_pkt_len);

    if (wifi_handle_data_from_io(ip, port, http_pkt, http_pkt_len) < 0) {
        sys_mfree(http_pkt);
        AT_TRACE("wifi_handle_data_from_io failed\r\n");
        goto Error;
    }

    AT_RSP_OK();
    return;

Error:
    AT_RSP_ERR();
    return;

Usage:
    AT_RSP("+HTTPSENDTOAPP=<ip>,<port>,<http_pkt_len>,<http_pkt>\r\n");
    AT_RSP_OK();
    return;
}
#else
static char *at_https_recv_data_from_mcu(uint32_t tx_len)
{
    char *tx_buf = NULL;

    tx_buf = sys_zalloc(tx_len);
    if (NULL == tx_buf) {
        AT_TRACE("Allocate client buffer failed (len = %u).\r\n", tx_len);
        return NULL;
    }

    AT_RSP_DIRECT(">\r\n", 3);

    // Block here to wait dma receive done
    at_hw_dma_receive((uint32_t)tx_buf, tx_len);

    return tx_buf;
}

void at_send_http_to_app(int argc, char **argv)
{
    char *endptr = NULL;
    char ip[16] = {0};
    uint16_t port = 0;
    char *http_pkt_tmp = NULL;
    uint16_t http_pkt_tmp_len = 0;
    char *http_pkt = NULL;
    uint32_t http_pkt_len = 0;

    AT_RSP_START(128);

    if (argc == 2 && argv[1][0] == AT_QUESTION) {
        goto Usage;
    }

    if (argc != 4) {
        AT_TRACE("invalid argc %d\r\n", argc);
        goto Error;
    }

    strncpy(ip, argv[1], sizeof(ip) - 1);
    ip[sizeof(ip) - 1] = '\0';

    AT_TRACE("[ATCMD-SPI] argv[1]='%s', argv[2]='%s', argv[3]='%s'\r\n",
             argv[1], argv[2], argv[3]);

    port = (uint16_t)strtoul((const char *)argv[2], &endptr, 10);
    AT_TRACE("[ATCMD-SPI] Parsed port from argv[2]='%s': port=%u\r\n", argv[2], port);
    if (port < 1024 || port > 65535) {
        AT_TRACE("invalid port %d\r\n", port);
        goto Error;
    }

    http_pkt_len = (uint32_t)strtoul((const char *)argv[3], &endptr, 10);

    http_pkt = at_https_recv_data_from_mcu(http_pkt_len);

    AT_TRACE("[ATCMD-SPI] >>> Calling wifi_handle_data_from_io: IP=%s, PORT=%u, LEN=%d\r\n",
             ip, port, http_pkt_len);

    if (wifi_handle_data_from_io(ip, port, http_pkt, http_pkt_len) < 0) {
        sys_mfree(http_pkt);
        AT_TRACE("wifi_handle_data_from_io failed\r\n");
        goto Error;
    }

    AT_RSP_OK();

    return;

Error:
    AT_RSP_ERR();
    return;

Usage:
    AT_RSP("+HTTPSENDTOAPP=<ip>,<port>,<http_pkt_len>,<http_pkt>\r\n");
    AT_RSP_OK();
    return;
}
#endif

void at_config_cert(int argc, char **argv)
{
    char *endptr = NULL;
    char *cert_type = NULL;
    char *cert_data = NULL;
    uint16_t cert_data_len = 0;

    AT_RSP_START(128);

    if (argc == 2 && argv[1][0] == AT_QUESTION) {
        goto Usage;
    }

    if (argc != 3) {
        AT_TRACE("invalid argc %d\r\n", argc);
        goto Error;
    }

    cert_type = at_string_parse(argv[1]);
    if (cert_type == NULL) {
        AT_TRACE("cert_type is NULL\r\n");
        goto Error;
    }

    if (strcmp(cert_type, "CA") != 0 && strcmp(cert_type, "CERT") != 0 && strcmp(cert_type, "KEY") != 0) {
        AT_TRACE("invalid cert type %s\r\n", cert_type);
        goto Error;
    }

    cert_data = at_string_parse(argv[2]);
    if (cert_data == NULL) {
        AT_TRACE("cert_data is NULL\r\n");
        goto Error;
    }

    cert_data_len = strlen(cert_data);

    if (strcmp(cert_type, "CA") == 0) {
        if (rdu_cert.ca_cert != NULL) {
            sys_mfree(rdu_cert.ca_cert);
            rdu_cert.ca_cert = NULL;
        }
        rdu_cert.ca_cert = (char *)sys_malloc(cert_data_len + 1);
        if (rdu_cert.ca_cert == NULL) {
            AT_TRACE("sys_malloc for rdu_cert.ca_cert fail.\r\n");
            goto Error;
        }

        rdu_cert.ca_cert_len = convert_slash_rn_to_newline(rdu_cert.ca_cert, cert_data, cert_data_len + 1);
        AT_TRACE("cert_type: %s, rdu_cert.ca_cert_len: %d\r\n", cert_type, rdu_cert.ca_cert_len);
        // sys_memcpy(rdu_cert.ca_cert, cert_data, cert_data_len);
        // rdu_cert.ca_cert[cert_data_len] = '\0';
        // rdu_cert.ca_cert_len = cert_data_len;
    } else if (strcmp(cert_type, "CERT") == 0) {
        if (rdu_cert.cert != NULL) {
            sys_mfree(rdu_cert.cert);
            rdu_cert.cert = NULL;
        }
        rdu_cert.cert = (char *)sys_malloc(cert_data_len + 1);
        if (rdu_cert.cert == NULL) {
            AT_TRACE("sys_malloc for rdu_cert.cert fail.\r\n");
            goto Error;
        }
        rdu_cert.cert_len = convert_slash_rn_to_newline(rdu_cert.cert, cert_data, cert_data_len + 1);
        AT_TRACE("cert_type: %s, rdu_cert.cert_len: %d\r\n", cert_type, rdu_cert.cert_len);
        // sys_memcpy(rdu_cert.cert, cert_data, cert_data_len);
        // rdu_cert.cert[cert_data_len] = '\0';
        // rdu_cert.cert_len = cert_data_len;
    } else if (strcmp(cert_type, "KEY") == 0) {
        if (rdu_cert.key_cert != NULL) {
            sys_mfree(rdu_cert.key_cert);
            rdu_cert.key_cert = NULL;
        }
        rdu_cert.key_cert = (char *)sys_malloc(cert_data_len + 1);
        if (rdu_cert.key_cert == NULL) {
            AT_TRACE("sys_malloc for rdu_cert.key_cert fail.\r\n");
            goto Error;
        }
        rdu_cert.key_cert_len = convert_slash_rn_to_newline(rdu_cert.key_cert, cert_data, cert_data_len + 1);
        AT_TRACE("cert_type: %s, rdu_cert.key_cert_len: %d\r\n", cert_type, rdu_cert.key_cert_len);
        // sys_memcpy(rdu_cert.key_cert, cert_data, cert_data_len);
        // rdu_cert.key_cert[cert_data_len] = '\0';
        // rdu_cert.key_cert_len = cert_data_len;
    }

    AT_RSP_OK();
    return;

Error:
    AT_RSP_ERR();
    return;

Usage:
    AT_RSP("+CERT=<cert_type>,<cert_data>\r\n");
    AT_RSP_OK();
    return;
}

void at_start_service(int argc, char **argv)
{
    char *endptr = NULL;
    char *protocol = NULL;

    AT_RSP_START(64);

    if (argc == 2 && argv[1][0] == AT_QUESTION) {
        goto Usage;
    }

    if (argc != 2) {
        AT_TRACE("invalid argc %d\r\n", argc);
        goto Error;
    }
#if 0
    protocol = at_string_parse(argv[1]);
    if (protocol == NULL) {
        AT_TRACE("protocol is NULL\r\n");
        goto Error;
    }
#else
    protocol = argv[1];
#endif
    AT_TRACE("protocol: %s\r\n", protocol);

    if (strcmp(protocol, "HTTPS") == 0) {
        wifi_netlink_ps_mode_set(WIFI_VIF_INDEX_DEFAULT, 0);
        start_httpd();
    } else {
        AT_TRACE("invalid protocol %s\r\n", protocol);
        goto Error;
    }

    AT_RSP_OK();
    return;

Error:
    AT_RSP_ERR();
    return;

Usage:
    AT_RSP("+START=<protocol>\r\n");
    AT_RSP_OK();
    return;
}

void at_stop_service(int argc, char **argv)
{
    char *endptr = NULL;

    AT_RSP_START(64);
    if (argc == 2 && argv[1][0] == AT_QUESTION) {
        goto Usage;
    }

    if (argc != 1) {
        AT_TRACE("invalid argc %d\r\n", argc);
        goto Error;
    }

    if (wifi_ap_rdu_server_is_started()) {
        stop_httpd();
    }

    AT_RSP_OK();
    return;

Error:
    AT_RSP_ERR();
    return;

Usage:
    AT_RSP("+STOP\r\n");
    AT_RSP_OK();
    return;
}


void at_https_recvdata_process(int argc, char **argv)
{
    int recv_len;
    struct recv_data_node *p_item;
    uint8_t *data_remain = NULL;

extern struct list send_2_mcu_data_list;
extern os_mutex_t send_2_mcu_data_list_lock;

    AT_RSP_START(RDU_SERVER_MAX_RECV_DATA_SIZE + 30);
    if (argc == 2) {
        if (argv[1][0] == AT_QUESTION) {
            goto Usage;
        } else {
            if (!list_is_empty(&send_2_mcu_data_list)) {
                recv_len = atoi(argv[1]);
                if (recv_len < 0 || recv_len > RDU_SERVER_MAX_RECV_DATA_SIZE) {
                    app_print("recv_len:%d error\r\n", recv_len);
                    goto Error;
                }

                sys_mutex_get(&send_2_mcu_data_list_lock);
                p_item = (struct recv_data_node *)list_pop_front(&send_2_mcu_data_list);

                if ((p_item != NULL) && p_item->data && (p_item->data_len > 0)) {
                    if (p_item->data_len <= recv_len) { // data length is smaller than request data length
                        // AT_RSP("+HTTPSRECVDATA:%d,", p_item->data_len);
                        if (rsp_buf_idx + p_item->data_len < RDU_SERVER_MAX_RECV_DATA_SIZE) {
                            // copy data to AT_RSP
                            sys_memcpy((rsp_buf + rsp_buf_idx), p_item->data, p_item->data_len);
                            rsp_buf_idx += p_item->data_len;
                        } else {
                            AT_TRACE("data_len:%d, too long, should not large than %d\r\n", p_item->data_len, RDU_SERVER_MAX_RECV_DATA_SIZE);
                        }
                        // AT_TRACE("HTTPSRECVDATA,len:%d\r\n", p_item->data_len);
                        sys_mfree(p_item->data);
                        sys_mfree(p_item);
                    } else {                            // data length is larger than request data length
                        AT_RSP("+HTTPSRECVDATA:-1,");
                    }
                }
                sys_mutex_put(&send_2_mcu_data_list_lock);
            } else {
                AT_RSP("+HTTPSRECVDATA:0,");
            }
        }
    }

    AT_RSP_OK();
    return;

Error:
    AT_RSP_ERR();
    return;
Usage:
    AT_RSP("Usage:\r\n");
    AT_RSP("    +HTTPSRECVDATA=<data_len>\r\n");
    AT_RSP_OK();
    return;
}

void at_config_http_timeout(int argc, char **argv)
{
    char *endptr = NULL;
    uint16_t timeout;

    AT_RSP_START(64);

    if (argc == 2 && argv[1][0] == AT_QUESTION) {
        goto Usage;
    }

    if (argc != 2) {
        AT_TRACE("invalid argc %d\r\n", argc);
        goto Error;
    }

    timeout = strtol(argv[1], &endptr, 10);
    if (*endptr != '\0') {
        goto Error;
    }

    AT_TRACE("timeout: %d\r\n", timeout);

    if (timeout < 1) {
        AT_TRACE("invalid timeout value %d\r\n", timeout);
        goto Error;
    }

    // Set the HTTP timeout
    set_http_timeout(timeout);

    AT_RSP_OK();
    return;

Error:
    AT_RSP_ERR();
    return;

Usage:
    AT_RSP("+TIMEOUT=<timeout>\r\n");
    AT_RSP_OK();
    return;
}
#endif

static void at_wifi_mac_query(int argc, char **argv)
{
    uint8_t *addr;

    AT_RSP_START(64);
    if ((argc != 1) || (argv[0][strlen(argv[0]) - 1] != AT_QUESTION)) {
        goto Usage;
    }

    addr = wifi_vif_mac_addr_get(WIFI_VIF_INDEX_DEFAULT);
    if (addr == NULL) {
        goto Error;
    }

    AT_RSP("+WIFIMAC:"MAC_FMT"\r\n", MAC_ARG_UINT8(addr));
    AT_RSP_OK();
    return;

Error:
    AT_RSP_ERR();
    return;
Usage:
    AT_RSP("+WIFIMAC?\r\n");
    AT_RSP_OK();
    return;
}

#if defined(VW553_GATEWAY_DIAGNOSTICS) && defined(VW553_GATEWAY_SPI)
#include "../diagnostics/binary_loopback.inc"
#endif

static const struct atcmd_entry atcmd_table[] = {
    /* ====== Base ====== */
    {"AT", at_entry},
#if defined(VW553_GATEWAY_DIAGNOSTICS) && defined(VW553_GATEWAY_SPI)
    {"AT+TY553XLOOP", at_binary_loopback},
#endif
    {"AT+HELP", at_help},
    {"AT+RST", at_reset},
    {"AT+GMR", at_version},
    {"AT+TASK", at_task},
    {"AT+HEAP", at_heap},
    {"AT+SYSRAM", at_sysram},
#ifndef CONFIG_ATCMD_SPI
    {"AT+UART", at_uart},
#endif
#ifdef CONFIG_FATFS_SUPPORT
    {"AT+FS", at_fs},
    {"AT+FSMOUNT", at_fsmount},
#endif
    /* ====== WLAN ====== */
#ifdef CFG_WLAN_SUPPORT
    {"AT+CWMODE", at_cw_mode_cur},
    {"AT+TY553XPS", at_tuya_ps},
    {"AT+CWMODE_CUR", at_cw_mode_cur},
    {"AT+CWJAP", at_cw_ap_cur_join},
    {"AT+CWJAP_CUR", at_cw_ap_cur_join},
    {"AT+CWLAP", at_cw_ap_list},
    {"AT+CWSTATE", at_cw_status},
    {"AT+CWSTATUS", at_cw_status},
    {"AT+CWQAP", at_cw_ap_quit},
    {"AT+CWSAP", at_cw_ap_cur_start},
    {"AT+CWSAP_CUR", at_cw_ap_cur_start},
    {"AT+CWLIF", at_cw_ap_client_list},
    {"AT+CWAUTOCONN", at_cw_auto_connect},
    {"AT+WIFIMAC", at_wifi_mac_query},
#ifdef CONFIG_SOFTAP_PROVISIONING
    {"AT+CWAPPROVISIONING", at_cw_ap_provisioning},
#endif
    /* ====== TCPIP ====== */
    {"AT+PING", at_cip_ping},
    {"AT+CIPSTA", at_cip_sta_ip},
    {"AT+CIPAP", at_cip_ap},
    {"AT+CIPSTART", at_cip_start},
    {"AT+CIPTCPOPT", at_cip_tcpopt},
    {"AT+CIPSEND", at_cip_send},
#ifdef CONFIG_ATCMD_SPI
    {"AT+CIPSDFILE", at_cip_send_file},
#endif
#if defined(CONFIG_ATCMD_SPI) || defined(VW553_GATEWAY_SPI)
    {"AT+CIPRECVDATA", at_cip_recvdata},
#endif
    {"AT+CIPSERVER", at_cip_server},
    {"AT+CIPCLOSE", at_cip_close},
    {"AT+CIPSTATUS", at_cip_status},
    {"AT+CIPMUX", at_cip_mux},
    {"AT+CIPSTATE", at_cip_state},
    {"AT+CIPMODE", at_cip_mode},
    {"AT+TY553XCAP", at_tuya_cap},
    {"AT+TY553XSERVER", at_tuya_server},
    {"AT+TY553XCLOSE", at_tuya_close_ack},
    {"AT+TY553XSTATE", at_tuya_state},
    {"AT+TRANSINTVL", at_trans_interval},
    {"AT+CIFSR", at_cip_ip_addr_get},
    {"AT+CIPDOMAIN", at_cip_domain},
#ifdef CONFIG_SNTP
    {"AT+CIPSNTPCFG", at_cip_sntp_set},
    {"AT+CIPSNTPTIME", at_cip_sntp_get_time},
    {"AT+CIPSNTPINTV", at_cip_sntp_set_intv},
#endif
#ifdef CONFIG_TINY_WEBSOCKETS
    {"AT+WSCFG", at_ws_cfg},
    {"AT+WSHEAD", at_ws_head},
    {"AT+WSOPEN", at_ws_open},
    {"AT+WSSEND", at_ws_send},
    {"AT+WSCLOSE", at_ws_close},
#endif
#ifdef CONFIG_MQTT
    {"AT+MQTTUSERCFG", at_mqtt_user_cfg},
    {"AT+MQTTLONGCLIENTID", at_mqtt_set_client_id},
    {"AT+MQTTLONGUSERNAME", at_mqtt_set_username},
    {"AT+MQTTLONGPASSWORD", at_mqtt_set_password},
    {"AT+MQTTCONNCFG", at_mqtt_conn_cfg},
    {"AT+MQTTCONN", at_mqtt_conn},
    {"AT+MQTTPUB", at_mqtt_pub},
    {"AT+MQTTPUBRAW", at_mqtt_pub_raw},
    {"AT+MQTTSUB", at_mqtt_sub},
    {"AT+MQTTUNSUB", at_mqtt_unsub},
    {"AT+MQTTCLEAN", at_mqtt_clean},
#endif /* CONFIG_MQTT */

#ifdef CONFIG_ATCMD_OTA_DEMO
    {"AT+OTADEMO", at_ota_demo_start},
    {"AT+CIUPDATE", at_fw_update},
#endif /* CONFIG_ATCMD_OTA_DEMO */
#ifdef CONFIG_WIFI_AP_RDU_SERVER
    {"AT+HTTPSENDTOAPP", at_send_http_to_app},
    {"AT+CERT", at_config_cert},
    {"AT+START", at_start_service}, // HTTPS or MQTT
    {"AT+STOP", at_stop_service},
    {"AT+TIMEOUT", at_config_http_timeout},
    {"AT+HTTPSRECVDATA", at_https_recvdata_process},
#endif
    /* ====== HTTP Client ====== */
#ifdef CONFIG_ATCMD_HTTP_CLIENT
    {"AT+HTTPCLIENT", at_httpc_req_send},
    {"AT+HTTPGETSIZE", at_httpc_getsize},
    {"AT+HTTPCGET", at_httpc_get},
    {"AT+HTTPCPOST", at_httpc_post},
    {"AT+HTTPCPUT", at_httpc_put},
    {"AT+HTTPURLCFG", at_httpc_url_cfg},
    {"AT+HTTPCHEAD", at_httpc_head_cfg},
#endif
#ifdef CONFIG_AZURE_F527_DEMO_SUPPORT
#ifndef CONFIG_ATCMD_SPI
    /* ====== Azure Cloud ====== */
    {"AT+AZCWJAP", at_azure_wifi_connect},
    {"AT+AZCOMC", at_azure_component_create},
    {"AT+AZCERT", at_azure_cert},
    {"AT+AZSYMKEY", at_azure_symkey},
    {"AT+AZEPT", at_azure_endpoint},
    {"AT+AZIDSP", at_azure_idsp},
    {"AT+AZDEVREGID", at_azure_regid},
    {"AT+AZPORT", at_azure_port},
    {"AT+AZPNPMODID", at_azure_pnp_modid},
    {"AT+AZDEVID", at_azure_devid},
    {"AT+AZHOSTNM", at_azure_host_name},
    {"AT+AZADUMANUF", at_azure_adu_manufacturer},
    {"AT+AZADUMOD", at_azure_adu_model},
    {"AT+AZADUPROV", at_azure_adu_provider},
    {"AT+AZADUPNM", at_azure_adu_updatename},
    {"AT+AZADUPVER", at_azure_adu_updatever},
    {"AT+AZCONN", at_azure_connect},
    {"AT+AZDISC", at_azure_disconnect},
    {"AT+AZTELS", at_azure_telemetry_update},
    {"AT+AZPROPS", at_azure_property_update},
    {"AT+AZPROPRSP", at_azure_property_rsp},
    {"AT+AZCMDRSP", at_azure_cmd_rsp},
    {"AT+AZSTAT", at_azure_state_get},
    //{"AT+AZOTARSP", at_azure_ota_rsp},
    {"AT+AZDEVUPT", at_azure_dev_update},  //directly update the value of slave device to azure
#endif //CONFIG_ATCMD_SPI
#endif //CONFIG_AZURE_F527_DEMO_SUPPORT
#endif //CFG_WLAN_SUPPORT

#ifdef CFG_BLE_SUPPORT
    {"AT+BLEENABLE", at_ble_enable},
    {"AT+BLEDISABLE", at_ble_disable},
    {"AT+BLENAME", at_ble_name},
    {"AT+BLEADDR", at_ble_bd_addr},
    {"AT+BLESETAUTH", at_ble_set_auth},
    {"AT+BLEPAIR", at_ble_pair},
    {"AT+BLEENCRYPT", at_ble_encrypt},
    {"AT+BLEPASSKEY", at_ble_passkey},
    {"AT+BLECOMPARE", at_ble_compare},
    {"AT+BLELISTENCDEV", at_ble_list_enc_dev},
    {"AT+BLECLEARENCDEV", at_ble_clear_enc_dev},

#if (BLE_CFG_ROLE & (BLE_CFG_ROLE_BROADCASTER | BLE_CFG_ROLE_PERIPHERAL))
    {"AT+BLEADVSTART", at_ble_adv_start},
    {"AT+BLEADVSTOP", at_ble_adv_stop},
    {"AT+BLEADVDATA", at_ble_adv_data},
    {"AT+BLEADVDATAEX", at_ble_adv_data_ex},
    {"AT+BLESCANRSPDATA", at_ble_scan_rsp_data},
    {"AT+BLEPASSTH", at_ble_passth_mode_enable},
    {"AT+BLEPASSTHAUTO", at_ble_passth_mode_auto_enable},
    {"AT+TY553XBLEREAD", at_tuya_ble_read},
    {"AT+BLEDADATRANS", at_ble_normal_trans_mode_enable},
    {"AT+BLEDADATRANSSEND", at_ble_normal_trans_mode_send},
    {"AT+BLEGATTSSVC", at_ble_gatts_list_svc},
    {"AT+BLEGATTSCHAR", at_ble_gatts_list_char},
    {"AT+BLEGATTSDESC", at_ble_gatts_list_desc},
    {"AT+BLEGATTSLISTALL", at_ble_gatts_list_all},
    {"AT+BLEGATTSNTF", at_ble_gatts_ntf},
    {"AT+BLEGATTSIND", at_ble_gatts_ind},
    {"AT+BLEGATTSSETATTRVAL", at_ble_gatts_set_attr_val},
#ifdef CFG_WLAN_SUPPORT
    {"AT+BLECOURIER", at_ble_courier_wifi},
#endif
#endif // (BLE_CFG_ROLE & (BLE_CFG_ROLE_BROADCASTER | BLE_CFG_ROLE_PERIPHERAL))

#if (BLE_APP_GATT_CLIENT_SUPPORT)
    {"AT+BLEGATTCDISCSVC", at_ble_gattc_disc_svc},
    {"AT+BLEGATTCDISCCHAR", at_ble_gattc_disc_char},
    {"AT+BLEGATTCDISCDESC", at_ble_gattc_disc_desc},
    {"AT+BLEGATTCRD", at_ble_gattc_read},
    {"AT+BLEGATTCWR", at_ble_gattc_write},
    {"AT+BLEPASSTHCLI", at_ble_passth_cli_mode_enable},
#endif

#if (BLE_CFG_ROLE & (BLE_CFG_ROLE_OBSERVER | BLE_CFG_ROLE_CENTRAL))
    {"AT+BLESCANPARAM", at_ble_scan_param},
    {"AT+BLESCAN", at_ble_scan},

#if (BLE_APP_PER_ADV_SUPPORT)
    {"AT+BLESYNC", at_ble_sync},
    {"AT+BLESYNCSTOP", at_ble_sync_stop},
#endif // (BLE_APP_PER_ADV_SUPPORT)
#endif // (BLE_CFG_ROLE & (BLE_CFG_ROLE_OBSERVER | BLE_CFG_ROLE_CENTRAL))

#if (BLE_CFG_ROLE & (BLE_CFG_ROLE_PERIPHERAL | BLE_CFG_ROLE_CENTRAL))
#if (BLE_CFG_ROLE & BLE_CFG_ROLE_CENTRAL)
    {"AT+BLECONN", at_ble_conn},
#endif // (BLE_CFG_ROLE & BLE_CFG_ROLE_CENTRAL)

    {"AT+BLECONNPARAM", at_ble_conn_param},
    {"AT+BLEDISCONN", at_ble_dis_conn},
    {"AT+BLEMTU", at_ble_mtu},
#if (BLE_APP_PHY_UPDATE_SUPPORT)
    {"AT+BLEPHY", at_ble_phy},
#endif //(BLE_APP_PHY_UPDATE_SUPPORT)
#if (BLE_APP_DATA_LEN_EXTEN_SUPPORT)
    {"AT+BLEDATALEN", at_ble_data_len},
#endif // (BLE_APP_DATA_LEN_EXTEN_SUPPORT)
#endif // (BLE_CFG_ROLE & (BLE_CFG_ROLE_PERIPHERAL | BLE_CFG_ROLE_CENTRAL))
#endif
    {"", NULL}
};
const uint32_t AT_CMD_TABLE_SZ = (sizeof(atcmd_table) / sizeof(atcmd_table[0]));

#ifdef CONFIG_ATCMD_SPI

#if 0
int at_spi_hw_is_idle(void)
{
    if (spi_manager.stat ==SPI_Slave_Idle)
        return 1;

    if (spi_manager.stat == SPI_Slave_AT_Recv) {
        if (spi_nss_status_get() == RESET) {
            printf("nss error detected\r\n");
            return 0;
        }
        if (at_dma_get_cur_received_num(128) != 0) {
            printf("error detected, nss=%d\r\n", spi_nss_status_get());
            return 0;
       } else {
            return (spi_nss_status_get() == SET);
       }
    }
    return 0;
}

#else
int at_spi_hw_is_idle(void)
{
    if (spi_manager.stat ==SPI_Slave_Idle)
        return 1;

    if (spi_nss_status_get() == RESET)
        return 0;

    if (spi_manager.stat == SPI_Slave_AT_Recv) {
        if (at_dma_get_cur_received_num(128) != 0) {
            printf("error detected, nss=%d\r\n", spi_nss_status_get());
            return 0;
        }

        return (spi_nss_status_get() == SET);
    }
    return 0;
}
#endif
/*!
    \brief      function used when SPI slave send to master using SPI DMA Tx
                function is mainly used when the input size is not fixed. An length
                header is added before the sent data.
    \param[in]  data send data
    \param[in]  size data size
    \retval     none
*/
void at_spi_send_with_handshake(char *data, int size)
{
    char *spi_send_data = NULL;
    int slen = size + SPI_SEND_LEN_FIELD;
    int ret = 0;

    if (size == 0 || data == NULL || size > SPI_SEND_LEN_MAX) {
        return;
    }

    /* 1. Prefix with spi header
        |----|----|----|----|----|
        |len3|len2|len1|len0|,   |
        |----|----|----|----|----|
    */
    spi_send_data = (char *)sys_malloc(slen);
    if (spi_send_data == NULL) {
        AT_TRACE("%s memory alloc fail\r\n", __func__);
        ret = -1;
        goto Exit;
    }

    snprintf(spi_send_data, SPI_SEND_LEN_FIELD + 1, "%04d,", size);
    sys_memcpy(spi_send_data + SPI_SEND_LEN_FIELD, data, size);

    // AT_TRACE_DATA("TX Data:", spi_send_data, slen);
    /* 2. Update spi slave stat */
    if (spi_manager.stat == SPI_Slave_AT_Recv)
        spi_manager.stat = SPI_Slave_AT_ACK;
    else if (spi_manager.stat == SPI_Slave_Data_Recv)
        spi_manager.stat = SPI_Slave_Data_ACK;
    else if (spi_manager.stat == SPI_Slave_File_Recv)
        spi_manager.stat = SPI_Slave_File_ACK;

    /* 3. Reconfig SPI using DMA TX */
    spi_manager.direction = SPI_Slave_TX_Dir;
    spi_dma_config(false, 0, true, (uint32_t)&spi_send_data[0], slen, 0);

    /* 4. Notify SPI Master that MISO is ready */
    spi_handshake_rising_trigger();

    /* 5. Waiting DMA TX done */
    ret = sys_sema_down(&at_hw_dma_sema, SPI_TRX_TIMEOUT);
    if (ret == OS_TIMEOUT) {
        AT_TRACE("TX timeout tx_cnt=%d, stat=%d, dir=%d\r\n", slen - dma_transfer_number_get(DMA_CH3),
                    spi_manager.stat, spi_manager.direction);
        AT_TRACE_DATA("TX Data:", spi_send_data, 50);
        ret = -2;
        goto Exit;
    }

    /* 6 update spi_manager state */
    AT_TRACE("send, s:%d, rx:%s, dir:%d\r\n", spi_manager.stat, at_hw_rx_buf, spi_manager.direction);
    if (spi_manager.stat == SPI_Slave_AT_ACK &&
        ((strncmp(at_hw_rx_buf, "AT+CIPSEND", 10) == 0) || (strncmp(at_hw_rx_buf, "AT+HTTPSENDTOAPP", 16) == 0))) {
        spi_manager.stat = SPI_Slave_Data_Recv;
        at_cmd_received = 0;
        sys_memset(at_hw_rx_buf, 0, ATCMD_FIXED_LEN);
    } else if (spi_manager.stat == SPI_Slave_AT_ACK && (strncmp(at_hw_rx_buf, "AT+CIPSDFILE", 12) == 0)) {
        spi_manager.stat = SPI_Slave_File_Recv;
        sys_memset(at_hw_rx_buf, 0, ATCMD_FIXED_LEN);
    } else if (spi_manager.stat == SPI_Slave_File_ACK || spi_manager.stat == SPI_Slave_File_Recv ||
            spi_manager.stat == SPI_Slave_File_Done) {
        at_cmd_received = 0;
        //TODO
    } else if (spi_manager.stat != SPI_Slave_AT_Recv) {
        AT_TRACE("send with handshake, stat=%d\r\n", spi_manager.stat);
    }

Exit:
    /* 7. free send data */
    if (spi_send_data)
        sys_mfree(spi_send_data);

    /* 8. back to atcmd recv mode */
    if (ret) {
        spi_manager.stat = SPI_Slave_Idle;
        at_spi_rcv_atcmd_config(0);
    }
}

void at_spi_rcv_atcmd_config(bool from_isr)
{
    uint32_t dma_channel;

    if (spi_manager.stat == SPI_Slave_Data_Recv ||
                spi_manager.stat == SPI_Slave_AT_Recv)
        AT_TRACE("Error, disorder seq %d, %s, stat %d\r\n",
                at_cmd_received, at_hw_rx_buf, spi_manager.stat);

    sys_memset(at_hw_rx_buf, 0, ATCMD_FIXED_LEN);
    at_hw_rx_buf_idx = 0;
    at_cmd_received = 0;

    /* 1. Reconfig SPI using DMA RX */
    spi_manager.direction = SPI_Slave_RX_Dir;
    spi_dma_config(true, (uint32_t)at_hw_rx_buf, false, 0, ATCMD_FIXED_LEN, from_isr);

    spi_manager.stat = SPI_Slave_AT_Recv;
}

/*!
    \brief      configure the SPI peripheral
    \param[in]  none
    \param[out] none
    \retval     none
*/
void at_spi_init(void)
{
    spi_slave_init();

    at_hw_rx_buf[0] = '\0';
    at_hw_rx_buf_idx = 0;
    at_cmd_received = 0;

    spi_enable();

    at_spi_rcv_atcmd_config(0);

    spi_handshake_gpio_config();

    AT_TRACE("AT SPI Slave Initialized\r\n");
}

void at_spi_deinit(void)
{
    spi_disable();
    spi_deinit();
}

static void at_spi_reconfig_from_isr(void)
{

    if (spi_manager.rx_dma_done == 0 || spi_manager.tx_dma_done == 0)
        return;

    AT_TRACE("rx dma irq is raised,%d, %d, %s\r\n", spi_manager.stat, spi_manager.direction, at_hw_rx_buf);
    spi_manager.tx_dma_done = 0;
    spi_manager.rx_dma_done = 0;

    if (spi_manager.direction == SPI_Slave_RX_Dir) {
        if (SPI_Slave_Data_Recv == spi_manager.stat || SPI_Slave_File_Recv == spi_manager.stat) {
            sys_sema_up_from_isr(&at_hw_dma_sema);
            goto exit;
        }

        if (SPI_Slave_Data_Recv != spi_manager.stat) {
            if (spi_manager.stat == SPI_Slave_AT_Recv)
                spi_manager.stat = SPI_Slave_AT_ACK;
            at_cmd_received = 1;
            goto exit;
        }
    } else if (spi_manager.direction == SPI_Slave_TX_Dir) {
        sys_sema_up_from_isr(&at_hw_dma_sema);

        if ((spi_manager.stat == SPI_Slave_File_ACK) ||
                ((spi_manager.stat == SPI_Slave_AT_ACK) && (strncmp(at_hw_rx_buf, "AT+CIPSDFILE", 12) == 0))) {
            goto exit;
        } else if ((spi_manager.stat == SPI_Slave_AT_ACK) &&
                   ((strncmp(at_hw_rx_buf, "AT+CIPSEND", 10) == 0) || (strncmp(at_hw_rx_buf, "AT+HTTPSENDTOAPP", 16) == 0))) {
            goto exit;
        }

        if ((spi_manager.stat == SPI_Slave_Data_ACK) || (spi_manager.stat == SPI_Slave_File_Done) ||
                (spi_manager.stat == SPI_Slave_AT_ACK)) {

            at_spi_rcv_atcmd_config(1);
        }
    }

exit:

    return;
}

#if 1

void at_spi_tx_dma_irq_hdl(uint32_t dma_channel)
{
    AT_TRACE("Tx irq raised\r\n");
    if (RESET != dma_interrupt_flag_get(SPI_TX_DMA_CH, DMA_INT_FLAG_FTF)) {
        dma_interrupt_flag_clear(SPI_TX_DMA_CH, DMA_INT_FLAG_FTF);
        spi_manager.tx_dma_done = 1;
    }

    at_spi_reconfig_from_isr();
}

void at_spi_rx_dma_irq_hdl(uint32_t dma_channel)
{
    AT_TRACE("Rx irq raised\r\n");
    if (RESET != dma_interrupt_flag_get(SPI_RX_DMA_CH, DMA_INT_FLAG_FTF)) {
        dma_interrupt_flag_clear(SPI_RX_DMA_CH, DMA_INT_FLAG_FTF);
        spi_manager.rx_dma_done = 1;
    }

    at_spi_reconfig_from_isr();
}

#else
void at_spi_tx_dma_irq_hdl(uint32_t dma_channel)
{
    if (RESET != dma_interrupt_flag_get(SPI_TX_DMA_CH, DMA_INT_FLAG_FTF)) {
        dma_interrupt_flag_clear(SPI_TX_DMA_CH, DMA_INT_FLAG_FTF);
    }
}

void at_spi_rx_dma_irq_hdl(uint32_t dma_channel)
{
    // Waiting TX done
    while (RESET == dma_interrupt_flag_get(SPI_TX_DMA_CH, DMA_INT_FLAG_FTF));

    dma_interrupt_flag_clear(SPI_TX_DMA_CH, DMA_INT_FLAG_FTF);

    if (RESET != dma_interrupt_flag_get(dma_channel, DMA_INT_FLAG_FTF)) {
        dma_interrupt_flag_clear(dma_channel, DMA_INT_FLAG_FTF);

        printf("rx dma irq is raised,%d, %d, %s\r\n", spi_manager.stat, spi_manager.direction, at_hw_rx_buf);

        if (spi_manager.direction == SPI_Slave_RX_Dir) {
            if (SPI_Slave_Data_Recv == spi_manager.stat || SPI_Slave_File_Recv == spi_manager.stat) {
                sys_sema_up_from_isr(&at_hw_dma_sema);
                goto exit;
            }

            if (SPI_Slave_Data_Recv != spi_manager.stat) {
                at_cmd_received = 1;
                goto exit;
            }
        } else if (spi_manager.direction == SPI_Slave_TX_Dir) {
            sys_sema_up_from_isr(&at_hw_dma_sema);

            if (spi_manager.stat == SPI_Slave_File_ACK ||
                (spi_manager.stat == SPI_Slave_AT_ACK && (strncmp(at_hw_rx_buf, "AT+CIPSDFILE", 12) == 0))) {
                    goto exit;
            } else if (spi_manager.stat == SPI_Slave_AT_ACK && (strncmp(at_hw_rx_buf, "AT+CIPSEND", 10) == 0)) {
                goto exit;
            }


            if ((spi_manager.stat == SPI_Slave_Data_ACK) || (spi_manager.stat == SPI_Slave_File_Done) ||
                spi_manager.stat == SPI_Slave_AT_ACK) {

//            if ((spi_manager.stat == SPI_Slave_Data_ACK) || (spi_manager.stat == SPI_Slave_File_Done) ||
//                    (spi_manager.stat == SPI_Slave_AT_ACK && strncmp(at_hw_rx_buf, "AT+CIPSEND", 10))) {

                at_spi_rcv_atcmd_config(1);
            }

        }
    }
exit:
    return;
}
#endif

static void at_spi_dma_receive(uint32_t address, uint32_t num)
{
    int ret = OS_OK;

    /* 1. update spi manager dir */
    spi_manager.direction = SPI_Slave_RX_Dir;

    /* 2. Reconfig SPI using DMA Rx */
    spi_dma_config(true, address, false, 0, num, 0);

    /* 3. Notify Master using a pulse */
    spi_handshake_rising_trigger();

    /* 4. Waiting RX Done */
    ret = sys_sema_down(&at_hw_dma_sema, SPI_TRX_TIMEOUT);
    if (ret == OS_TIMEOUT) {
        AT_TRACE("receive timeout, rx_cnt=%d\r\n", num - dma_transfer_number_get(DMA_CH2));
        ret = -2;
        goto exit;
    }

exit:
    /* 5. back to atcmd recv if error occurs */
    if (ret) { //back to atcmd rcv
        AT_TRACE("back to atcmdrcv, stat=%d\r\n", spi_manager.stat);
        spi_manager.stat = SPI_Slave_Idle;
        at_spi_rcv_atcmd_config(0);
    }
}

static void at_spi_dma_receive_config(void)
{
    spi_tx_idle_wait();

    eclic_irq_enable(DMA_Channel2_IRQn, 8, 0);

    spi_interrupt_disable(SPI_INT_RBNE);
    rcu_periph_clock_enable(RCU_DMA);
    spi_dma_single_mode_config(DMA_PERIPH_TO_MEMORY);
}

static void at_spi_irq_receive_config(void)
{
    uint32_t dma_channel = DMA_CH2;

    eclic_irq_disable(DMA_Channel2_IRQn);
    spi_dma_disable(SPI_DMA_RECEIVE);
}

static void at_spi_dma_receive_start(uint32_t address, uint32_t num)
{
    uint32_t dma_channel;

    spi_dma_single_mode_config(DMA_PERIPH_TO_MEMORY);

    dma_channel = DMA_CH2;
    dma_memory_address_config(dma_channel, DMA_MEMORY_0, address);
    dma_transfer_number_config(dma_channel, num);
    dma_channel_enable(dma_channel);
    spi_dma_enable(SPI_DMA_RECEIVE);
}

static void at_spi_dma_receive_stop(void)
{
    uint32_t dma_channel;

    dma_channel = DMA_CH2;

    dma_interrupt_flag_clear(dma_channel, DMA_INT_FLAG_FTF);
    dma_interrupt_disable(dma_channel, DMA_INT_FTF);
    dma_channel_disable(dma_channel);
}

static void at_spi_dma_send_stop(void)
{
    uint32_t dma_channel;

    dma_channel = DMA_CH3;

    dma_interrupt_flag_clear(dma_channel, DMA_INT_FLAG_FTF);
    dma_interrupt_disable(dma_channel, DMA_INT_FTF);
    dma_channel_disable(dma_channel);
}

/*======================== SPI above ===================*/
#else
#undef isprint
#define in_range(c, lo, up)  ((uint8_t)c >= lo && (uint8_t)c <= up)
#define isprint(c)           in_range(c, 0x20, 0xff)
static void at_uart_rx_irq_hdl(uint32_t usart_periph)
{
    char ch;

    usart_interrupt_disable(usart_periph, USART_INT_RBNE);
    while (1) {
        // We should have chance to check overflow error
        // Otherwise it may cause dead loop handle rx interrupt
        if (RESET != usart_flag_get(usart_periph, USART_FLAG_ORERR)) {
            usart_flag_clear(usart_periph, USART_FLAG_ORERR);
        }

        if ((RESET != usart_flag_get(usart_periph, USART_FLAG_RBNE))) {
            ch = (char)usart_data_receive(usart_periph);
        } else {
            break;
        }

#ifdef VW553_GATEWAY_SPI
        at_rx_consume_byte((uint8_t)ch);
#else
        if (ch == '\0') {
            break;
        }

        if (isprint(ch)) {
            at_hw_rx_buf[at_hw_rx_buf_idx++] = ch;
            if (at_hw_rx_buf_idx >= AT_HW_RX_BUF_SIZE) {
                at_hw_rx_buf_idx = 0;
            }
            //AT_TRACE("%c", ch);
        } else if (ch == '\r') { /* putty doesn't transmit '\n' */
            at_hw_rx_buf[at_hw_rx_buf_idx] = '\0';
            //AT_TRACE("\r\n");
            if (at_hw_rx_buf_idx > 0) {
                at_cmd_received = 1;
            }
            sys_wakelock_release(LOCK_ID_USART);
        } else if (ch == '\b') { /* non-destructive backspace */
            if (at_hw_rx_buf_idx > 0) {
                at_hw_rx_buf[--at_hw_rx_buf_idx] = '\0';
            }
        }
#endif
    }

    usart_interrupt_enable(usart_periph, USART_INT_RBNE);
}

static void at_uart_init(void)
{
    if (at_uart_conf.usart_periph == USART0) {
        eclic_irq_enable(USART0_IRQn, 0xb, 0);
    } else if (at_uart_conf.usart_periph == UART1) {
        eclic_irq_enable(UART1_IRQn, 0xb, 0);
    } else if (at_uart_conf.usart_periph == UART2) {
        eclic_irq_enable(UART2_IRQn, 0xb, 0);
    }
    uart_config(at_uart_conf.usart_periph, at_uart_conf.baudrate, false, false, false);
    uart_irq_callback_register(at_uart_conf.usart_periph, at_uart_rx_irq_hdl);
}

static void at_uart_deinit(void)
{
    uart_irq_callback_unregister(at_uart_conf.usart_periph);
    usart_interrupt_disable(at_uart_conf.usart_periph, USART_INT_RBNE);
    usart_deinit(at_uart_conf.usart_periph);
}

static void at_uart_send_raw(const char *data, int size)
{
    if (size == 0) {
        return;
    }

    while (size > 0) {
        uart_putc_noint(at_uart_conf.usart_periph, *data++);
        size--;
    }
}

static bool at_uart_rx_is_ongoing(void)
{
    return (at_hw_rx_buf_idx > 0) ? true : false;
}

static void at_uart_prompt_dma_start(uint32_t address, uint32_t num)
{
    uint32_t dma_channel;

    sys_sema_down(&at_hw_tx_sema, 0);
    uart_tx_idle_wait(at_uart_conf.usart_periph);

    uart_config(at_uart_conf.usart_periph, at_uart_conf.baudrate, false, true, false);

    /* The payload DMA is armed as soon as the CIPSEND line has been parsed.
     * A byte of that line can still sit in the RX FIFO (typically its trailing
     * LF); the DMA would then record it as the first payload byte and shift the
     * whole datagram by one byte, which silently corrupts TLS records. The host
     * only sends the payload after the '>' prompt, so draining now cannot cut a
     * real payload byte. */
    while (RESET != usart_flag_get(at_uart_conf.usart_periph, USART_FLAG_RBNE)) {
        (void)usart_data_receive(at_uart_conf.usart_periph);
    }

    switch (at_uart_conf.usart_periph) {
    case USART0:
        eclic_irq_enable(DMA_Channel2_IRQn, 8, 0);
        dma_channel = DMA_CH2;
        break;
    case UART1:
        eclic_irq_enable(DMA_Channel0_IRQn, 8, 0);
        dma_channel = DMA_CH0;
        break;
    case UART2:
    default:
        eclic_irq_enable(DMA_Channel5_IRQn, 8, 0);
        dma_channel = DMA_CH5;
        break;
    }

    dma_memory_address_config(dma_channel, DMA_MEMORY_0, address);
    dma_transfer_number_config(dma_channel, num);
    dma_channel_enable(dma_channel);
    sys_sema_up(&at_hw_tx_sema);
}

static void at_uart_prompt_dma_wait(void)
{
    sys_sema_down(&at_hw_dma_sema, 0);
    sys_sema_down(&at_hw_tx_sema, 0);
    at_hw_dma_receive_stop();
    usart_dma_receive_config(at_uart_conf.usart_periph, USART_RECEIVE_DMA_DISABLE);

    uart_config(at_uart_conf.usart_periph, at_uart_conf.baudrate, false, false, false);
    sys_sema_up(&at_hw_tx_sema);
}

static void at_uart_dma_receive(uint32_t address, uint32_t num)
{
    at_uart_prompt_dma_start(address, num);
    at_uart_prompt_dma_wait();
}

static void at_uart_dma_receive_config(void)
{
    uart_tx_idle_wait(at_uart_conf.usart_periph);

    uart_config(at_uart_conf.usart_periph, at_uart_conf.baudrate, false, true, false);

    switch (at_uart_conf.usart_periph) {
    case USART0:
        eclic_irq_enable(DMA_Channel2_IRQn, 8, 0);
        break;
    case UART1:
        eclic_irq_enable(DMA_Channel0_IRQn, 8, 0);
        break;
    case UART2:
    default:
        eclic_irq_enable(DMA_Channel5_IRQn, 8, 0);
        break;
    }

}

static void at_uart_irq_receive_config(void)
{
    uint32_t dma_channel;

    switch (at_uart_conf.usart_periph) {
    case USART0:
        eclic_irq_disable(DMA_Channel2_IRQn);
        dma_channel = DMA_CH2;
        break;
    case UART1:
        eclic_irq_disable(DMA_Channel0_IRQn);
        dma_channel = DMA_CH0;
        break;
    case UART2:
    default:
        eclic_irq_disable(DMA_Channel5_IRQn);
        dma_channel = DMA_CH5;
        break;
    }

    usart_dma_receive_config(at_uart_conf.usart_periph, USART_RECEIVE_DMA_DISABLE);
    uart_config(at_uart_conf.usart_periph, at_uart_conf.baudrate, false, false, false);
}

static void at_uart_dma_receive_start(uint32_t address_0, uint32_t address_1, uint32_t num)
{
    uint32_t dma_channel;

    uart_dma_single_mode_config(at_uart_conf.usart_periph, DMA_PERIPH_TO_MEMORY);

    switch (at_uart_conf.usart_periph) {
    case USART0:
        dma_channel = DMA_CH2;
        break;
    case UART1:
        dma_channel = DMA_CH0;
        break;
    case UART2:
    default:
        dma_channel = DMA_CH5;
        break;
    }

    dma_memory_address_config(dma_channel, DMA_MEMORY_0, address_0);
    if (address_1) {
        dma_switch_buffer_mode_config(dma_channel, address_1, DMA_MEMORY_0);
        dma_switch_buffer_mode_enable(dma_channel);
    }
    dma_transfer_number_config(dma_channel, num);
    dma_channel_enable(dma_channel);
}

static void at_uart_dma_receive_stop(void)
{
    uint32_t dma_channel;

    switch (at_uart_conf.usart_periph) {
    case USART0:
        dma_channel = DMA_CH2;
        break;
    case UART1:
        dma_channel = DMA_CH0;
        break;
    case UART2:
    default:
        dma_channel = DMA_CH5;
        break;
    }

    dma_interrupt_flag_clear(dma_channel, DMA_INT_FLAG_FTF);
    dma_interrupt_disable(dma_channel, DMA_INT_FTF);
    dma_channel_disable(dma_channel);
}
#endif

void at_uart_rx_dma_irq_hdl(uint32_t dma_channel)
{
    if(RESET != dma_interrupt_flag_get(dma_channel, DMA_INT_FLAG_FTF)){
        dma_interrupt_flag_clear(dma_channel, DMA_INT_FLAG_FTF);
        sys_sema_up_from_isr(&at_hw_dma_sema);
    }
}

static int at_hw_init(void)
{
    memset(at_hw_rx_buf, 0, AT_HW_RX_BUF_SIZE);
    at_hw_rx_buf_idx = 0;

#ifdef VW553_GATEWAY_SPI
    memset(at_spi_pending_rx, 0, sizeof(at_spi_pending_rx));
    at_spi_pending_head = 0;
    at_spi_pending_used = 0;
    if (gateway_spi_transport_init(at_spi_rx_can_accept, at_spi_rx_bytes, at_spi_rx_reset) != 0) {
        AT_TRACE("SPI AT transport initialization failed\r\n");
        return -1;
    }
#elif defined(CONFIG_ATCMD_SPI)
    at_spi_init();
#else
    at_uart_init();
#endif
    return 0;
}

static void at_hw_deinit(void)
{
#ifdef VW553_GATEWAY_SPI
    gateway_spi_transport_deinit();
#elif defined(CONFIG_ATCMD_SPI)
    at_spi_deinit();
#else
    at_uart_deinit();
#endif

    memset(at_hw_rx_buf, 0, AT_HW_RX_BUF_SIZE);
    at_hw_rx_buf_idx = 0;
}

void at_hw_send_frame(const at_hw_send_fragment_t *fragments, uint32_t count)
{
    uint32_t i;

    if ((fragments == NULL) || (count == 0)) {
        return;
    }

#ifdef VW553_GATEWAY_SPI
    uint32_t total_size = 0;
    uint32_t offset = 0;
    char *frame = NULL;

    for (i = 0; i < count; i++) {
        if (fragments[i].data != NULL) {
            total_size += fragments[i].size;
        }
    }
    if (total_size == 0) {
        return;
    }
    frame = sys_malloc(total_size);
    if (frame == NULL) {
        return;
    }
    for (i = 0; i < count; i++) {
        if (fragments[i].data == NULL || fragments[i].size == 0) {
            continue;
        }
        sys_memcpy(frame + offset, fragments[i].data, fragments[i].size);
        offset += fragments[i].size;
    }
    gateway_spi_transport_write((const uint8_t *)frame, total_size);
    sys_mfree(frame);
#elif defined(CONFIG_ATCMD_SPI)
    uint32_t total_size = 0;
    uint32_t offset = 0;
    char *frame = NULL;

    for (i = 0; i < count; i++) {
        if (fragments[i].data == NULL) {
            continue;
        }
        total_size += fragments[i].size;
    }

    if (total_size == 0) {
        return;
    }

    frame = sys_malloc(total_size);
    DEBUG_ASSERT(frame != NULL);
    if (frame == NULL) {
        return;
    }

    for (i = 0; i < count; i++) {
        if ((fragments[i].data == NULL) || (fragments[i].size == 0)) {
            continue;
        }
        sys_memcpy(frame + offset, fragments[i].data, fragments[i].size);
        offset += fragments[i].size;
    }

    at_spi_send_with_handshake(frame, (int)total_size);
    sys_mfree(frame);
#else
    DEBUG_ASSERT(at_hw_tx_sema != NULL);
    if (at_hw_tx_sema == NULL) {
        return;
    }

    sys_sema_down(&at_hw_tx_sema, 0);
    for (i = 0; i < count; i++) {
        if ((fragments[i].data == NULL) || (fragments[i].size == 0)) {
            continue;
        }
        at_uart_send_raw(fragments[i].data, (int)fragments[i].size);
    }
    sys_sema_up(&at_hw_tx_sema);
#endif
}

void at_hw_send(char *data, int size)
{
    at_hw_send_fragment_t fragment;

    if ((data == NULL) || (size <= 0)) {
        return;
    }

    fragment.data = data;
    fragment.size = (uint32_t)size;
    at_hw_send_frame(&fragment, 1);
}

int at_hw_dma_receive(uint32_t address, uint32_t num)
{
#ifdef VW553_GATEWAY_SPI
    if (gateway_spi_transport_arm_rx((uint8_t *)address, num) != 0) {
        return -1;
    }
    return gateway_spi_transport_wait_rx(GW_SPI_WAIT_MS);
#elif defined(CONFIG_ATCMD_SPI)
    return at_spi_dma_receive(address, num);
#else
    at_uart_dma_receive(address, num);
    return 0;
#endif
}

int at_hw_dma_receive_with_prompt(uint32_t address, uint32_t num, char *prompt, int prompt_size)
{
#ifdef VW553_GATEWAY_SPI
    if (gateway_spi_transport_arm_rx((uint8_t *)address, num) != 0) {
        return -1;
    }
    at_hw_send(prompt, prompt_size);
    return gateway_spi_transport_wait_rx(GW_SPI_WAIT_MS);
#elif defined(CONFIG_ATCMD_SPI)
    at_hw_send(prompt, prompt_size);
    return at_spi_dma_receive(address, num);
#else
    /* Arm RX DMA before exposing '>' to the host. Otherwise the first payload
     * bytes can arrive while the UART is still in interrupt-RX mode and are
     * consumed outside DMA, leaving this call blocked forever. */
    at_uart_prompt_dma_start(address, num);
    at_hw_send(prompt, prompt_size);
    at_uart_prompt_dma_wait();
    return 0;
#endif
}

uint32_t at_dma_get_cur_received_num(uint32_t size)
{
    uint32_t dma_channel;

#ifdef CONFIG_ATCMD_SPI
    dma_channel = DMA_CH2;
#else
    switch (at_uart_conf.usart_periph) {
    case USART0:
        dma_channel = DMA_CH2;
        break;
    case UART1:
        dma_channel = DMA_CH0;
        break;
    case UART2:
    default:
        dma_channel = DMA_CH5;
        break;
    }
#endif
    return (size - dma_transfer_number_get(dma_channel));
}

static void at_hw_dma_receive_config(void)
{
#ifdef CONFIG_ATCMD_SPI
    at_spi_dma_receive_config();
#else
    at_uart_dma_receive_config();
#endif
}

static void at_hw_dma_receive_start(uint32_t address_0, uint32_t address_1, uint32_t num)
{
#ifdef CONFIG_ATCMD_SPI
    at_spi_dma_receive_start(address_0, num);
#else
    at_uart_dma_receive_start(address_0, address_1, num);
#endif
}

static void at_hw_dma_receive_stop(void)
{
#ifdef CONFIG_ATCMD_SPI
    at_spi_dma_receive_stop();
#else
    at_uart_dma_receive_stop();
#endif
}

static void at_hw_irq_receive_config(void)
{
#ifdef CONFIG_ATCMD_SPI
    at_spi_irq_receive_config();
#else
    at_uart_irq_receive_config();
#endif
}

static void at_hw_fill_rx_buf(char *p, uint8_t len)
{
    sys_memcpy(at_hw_rx_buf, p, len);
    at_cmd_received = 1;
#ifdef CONFIG_ATCMD_SPI
    sys_wakelock_release(LOCK_ID_SPI);
#else
    sys_wakelock_release(LOCK_ID_USART);
#endif
}

static char *get_next_param(char **params)
{
    char *ptr = *params, *next;
    char sep = AT_SEPARATE;

    if (!ptr)
        return NULL;

    if (ptr[0] == '\'') {
        sep = ptr[0];
        ptr++;
    }

    next = strchr(ptr, sep);
    if (next) {
        *next++ = '\0';
        while (*next == AT_SPACE)
            next++;
        if (*next == '\0')
            next = NULL;
    }
    *params = next;
    return ptr;
}

/*!
    \brief      parse AT command
    \param[in]  atcmd: the pointer of AT command
    \param[in]  argv: the pointer to the array that holds the parameters
    \param[out] none
    \retval     none
*/
static int atcmd_parse(char *atcmd, char **argv)
{
    int32_t i;
    int32_t argc = 0;
    char *param;
    char *buf;
    uint32_t size;

    if (atcmd == NULL) {
        return -1;
    }

    buf = atcmd;
    size = strlen(atcmd);

    /* Get command */
    argv[argc] = buf;
    for (i = 0; i < size; i++) {
        if (*buf == AT_EQU) {
            break;
        } else if ((*buf == AT_CR) || (*buf == AT_LF)) {
            goto Exit;
        } else {
            buf++;
        }
    }
    if (i == size)
        goto Exit;

    /* Get parameters */
    *buf++ = '\0';
    argc++;

    param = get_next_param(&buf);
    while (param && (argc < AT_MAX_ARGC)) {
        argv[argc] = param;
        argc++;
        param = get_next_param(&buf);
    }

    for (i = 0; i < argc; i++) {
        AT_TRACE("argv[%d] = %s\r\n", i, argv[i]);
    }
    return argc;

Exit:
    *buf = '\0';
    argc++;
    return argc;
}

static void atcmd_task(void *param)
{
    int argc = 0, i = 0;
    char *argv[AT_MAX_ARGC];

#ifdef CFG_WLAN_SUPPORT
    wifi_wait_ready();
#endif

#ifdef CFG_BLE_SUPPORT
    ble_wait_ready();
#endif

#ifndef CONFIG_ATCMD_SPI
    AT_RSP_DIRECT("READY\r\n", 7);
#endif

    for (;;) {
        while (at_cmd_received == 0) {
            sys_ms_sleep(2);
        }

        if (at_task_exit == 1)
            break;

#ifdef CONFIG_ATCMD_SPI
        if (spi_manager.stat != SPI_Slave_AT_ACK) {
            at_cmd_received = 0;
            AT_TRACE("Unexpected, %s, spi_manager->stat=%d\r\n", at_hw_rx_buf, spi_manager.stat);
            at_spi_rcv_atcmd_config(0);
            goto cont;
       }
#endif

        if (at_hw_rx_buf[0] == '\0') {
            at_cmd_received = 0;
            goto cont;
        } else {
            argc = atcmd_parse(at_hw_rx_buf, argv);
            if (argc == 0)
                goto cont;
        }
        for (i = 0; i < AT_CMD_TABLE_SZ - 1; i++) {
            if ((strcmp(argv[0], atcmd_table[i].name) == 0) ||
                (strncmp(argv[0], atcmd_table[i].name, strlen(atcmd_table[i].name)) == 0
                && argv[0][strlen(argv[0]) - 1] == AT_QUESTION
                && (strlen(argv[0]) == strlen(atcmd_table[i].name) + 1))) {
                if (atcmd_table[i].exec) {
                    atcmd_table[i].exec(argc, argv);
                }
                break;
            }
        }

        if (i == AT_CMD_TABLE_SZ - 1) {//not found
            AT_TRACE("Invalid atcmd, %s\r\n", at_hw_rx_buf);
            AT_RSP_DIRECT("ERROR\r\n", 7);
        }
cont:
        AT_TRACE("# ");
#ifndef CONFIG_ATCMD_SPI
        at_hw_rx_buf[0] = '\0';
        at_hw_rx_buf_idx = 0;
        at_cmd_received = 0;
#endif
#ifdef VW553_GATEWAY_SPI
        at_spi_rx_pending_drain();
#endif
    }

    sys_task_delete(NULL);
}

int atcmd_init(void)
{
    int ret = 0;

#if !defined(CONFIG_ATCMD_SPI) && !defined(VW553_GATEWAY_SPI)
    if (LOG_UART == AT_UART) {
        AT_TRACE("AT_UART and LOG_UART select the same uart. Please seperate them.\r\n");
        ret = -1;
        goto Exit;
    }
#endif
    at_cmd_received = 0;

    if (at_hw_init() != 0) {
        ret = -6;
        goto Exit;
    }
    cip_info_init();

    if (sys_sema_init(&at_hw_dma_sema, 0)) {
        ret = -2;
        goto Exit;
    }

    if (sys_sema_init(&at_hw_tx_sema, 1)) {
        ret = -3;
        goto Exit;
    }

    if (sys_sema_init(&at_ble_async_sema, 0)) {
        ret = -4;
        goto Exit;
    }

    if (sys_task_create_dynamic((const uint8_t *)"ATCMD",
            ATCMD_STACK_SIZE, ATCMD_PRIORITY, atcmd_task, NULL) == NULL) {
        ret = -5;
    }

Exit:
    if (ret) {
        AT_TRACE("%s: return %d\r\n", __func__, ret);

        if (at_hw_dma_sema) {
            sys_sema_free(&at_hw_dma_sema);
            at_hw_dma_sema = NULL;
        }

        if (at_hw_tx_sema) {
            sys_sema_free(&at_hw_tx_sema);
            at_hw_tx_sema = NULL;
        }

        if (at_ble_async_sema) {
            sys_sema_free(&at_ble_async_sema);
            at_ble_async_sema = NULL;
        }
    }
    return ret;
}

void atcmd_deinit(void)
{
    at_task_exit = 1;

    sys_ms_sleep(100);  //wait atcmd task finished and idle task released the task tcb

    at_hw_deinit();

    cip_info_reset();

    if (at_hw_dma_sema) {
        sys_sema_free(&at_hw_dma_sema);
        at_hw_dma_sema = NULL;
    }

    if (at_hw_tx_sema) {
        sys_sema_free(&at_hw_tx_sema);
        at_hw_tx_sema = NULL;
    }

    if (at_ble_async_sema) {
        sys_sema_free(&at_ble_async_sema);
        at_ble_async_sema = NULL;
    }
}
#endif

#if 0
static void atcmd_common_help_cb(void)
{
    AT_RSP("\t%s\n", atcmd_table[0].name);
    return;
}

static uint8_t atcmd_common_handle(void *data, void **cmd)
{
    const struct atcmd_entry *w_cmd = atcmd_table;
    char *data_tmp = (char *)data;

    if (cmd_mode_type_get() != CMD_MODE_TYPE_AT && strcmp(data_tmp, "AT"))
    {
        return CLI_UNKWN_CMD;
    }

    while (w_cmd->exec) {
        if (!strcmp(data_tmp, w_cmd->name) ||
            (!strncmp(data_tmp, w_cmd->name, strlen(w_cmd->name)) && data_tmp[strlen(w_cmd->name)] == AT_QUESTION))
        {
            *cmd = w_cmd->exec;
            break;
        }
        w_cmd++;
    }
    if (w_cmd->exec == NULL) {
        at_rsp_error();
        return CLI_UNKWN_CMD;
    }
    return CLI_SUCCESS;
}

/*!
    \brief      parse AT command
    \param[in]  atcmd: the pointer of AT command
    \param[in]  argv: the pointer to the array that holds the parameters
    \param[out] none
    \retval     none
*/
static int atcmd_parse(char *atcmd, char **argv)
{
    int32_t i;
    int32_t argc = 0;

    if (atcmd == NULL) {
        return -1;
    }
    char *buf = atcmd;
    uint32_t size = strlen(atcmd);

    /* Get command */
    argv[argc] = buf;
    for (i = 0; i < size; i++) {
        if (*buf == AT_EQU) {
            break;
        } else if ((*buf == AT_CR) || (*buf == AT_LF)) {
            goto Exit;
        } else {
            buf++;
        }
    }
    if (i == size)
        goto Exit;

    /* Get parameters */
    *buf++ = '\0';
    argc++;
    while((argc < AT_MAX_ARGC) && (*buf != '\0')) {
        argv[argc] = buf;
        argc++;
        buf++;

        while ((*buf != AT_SEPARATE) && (*buf != '\0')) {
            buf++;
        }
        if (*buf != '\0') {
            *buf = '\0';
            buf ++;
        }
        while (*buf == AT_SPACE) {
            *buf = '\0';
            buf ++;
        }
    }

    return argc;

Exit:
    *buf = '\0';
    argc++;
    return argc;
}

int atcmd_init(void)
{
    return cmd_module_reg(CMD_MODULE_ATCMD, NULL, atcmd_common_handle, atcmd_common_help_cb, atcmd_parse);
}
#endif
