/*!
    \file    atcmd_tcpip.h
    \brief   AT command TCPIP part for GD32VW55x SDK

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

#ifndef __ATCMD_TCPIP_H__
#define __ATCMD_TCPIP_H__

#include "lwipopts.h"
#include "lwip/netdb.h"
#include "slist.h"
#include "../gateway_tx_queue.h"

#define CIP_TYPE_TCP                 0
#define CIP_TYPE_UDP                 1
#define CIP_ROLE_CLIENT              0
#define CIP_ROLE_SERVER              1
#define MAX_CLIENT_NUM               (MEMP_NUM_NETCONN - 1 - 2)  /* Reserved 1 netconn for tcp server, 2 for local socket */
#define MAX_SERVER_NUM               4

#define CIP_RECV_STACK_SIZE          512
#define CIP_RECV_PRIO                OS_TASK_PRIORITY(1)

#define PASSTH_TX_BUF_LEN               8192
#define PASSTH_START_TRANSFER_LEN       2920
#define PASSTH_TERMINATE_STR            "+++"
#define CIP_TRANSFER_INTERVAL_DEFAULT   20 //ms

#define FILE_MAX_LEN                    0x6400000 //100MB
#define FILE_MAX_SEGMENT_LEN            0x100000  //1MB
#define FILE_SEGMENT_CRC_LEN            4 //4Bytes

typedef enum _trans_mode {
    CIP_TRANS_MODE_NORMAL = 0,
#ifndef CONFIG_ATCMD_SPI
    CIP_TRANS_MODE_PASSTHROUGH,
#else
    CIP_TRANS_MODE_FILE_TRANSFER,
#endif
} trans_mode_t;

typedef enum _mux_mode {
    CIP_MUX_MODE_SIGNLE = 0,
    CIP_MUX_MODE_MULTIPLE,
} mux_mode_t;

#define MAX_RECV_DATA_NUM_IN_LIST 20
#define AT_ONDEMAND_RX_MAX_LEN 2048
#define CIP_MAX_SEND 4096U
typedef struct _client_info {
    int         fd;
    uint8_t     type;
    uint8_t     role;
    uint8_t     stop_flag;
    uint32_t    generation;
    int         listener_fd;
    uint32_t    remote_ip;
    uint16_t    remote_port;
    uint16_t    local_port;
    gateway_tx_queue_t tx_queue;
    /* lwIP socket send and receive run in different gateway tasks. Serialize
     * them at the adapter boundary so one netconn is never advanced by both
     * paths at the same time. */
    os_mutex_t  socket_lock;
#if defined(CONFIG_ATCMD_SPI) || defined(VW553_GATEWAY_SPI)
    uint8_t     rx_ready_notified;
#endif
#ifdef CONFIG_ATCMD_SPI
    struct list recv_data_list;
    os_mutex_t  list_lock;
#endif
} client_info_t;

typedef struct _server_info {
    int         fd;
    uint16_t    port;
    uint8_t     type;
    uint8_t     stop;
    uint32_t    generation;
} server_info_t;

typedef struct _cip_info {
    volatile uint8_t trans_mode;
    uint32_t        trans_intvl;
    server_info_t   srv[MAX_SERVER_NUM];
    client_info_t   cli[MAX_CLIENT_NUM];
    uint32_t        cli_num;
    uint32_t        next_cli_generation;
    int             last_free_fd;
    int             last_free_con_id;
    uint32_t        last_free_generation;
} cip_info_t;

#ifdef CONFIG_ATCMD_SPI
#define AT_SPI_MAX_DATA_LEN         AT_ONDEMAND_RX_MAX_LEN
struct recv_data_node {
    struct list_hdr list_hdr;
    uint8_t *data;
    size_t  data_len;
};
#endif

enum at_local_event_id
{
    AT_LOCAL_TCP_SEND_EVENT = 1,
    AT_LOCAL_UDP_SEND_EVENT = 2,
    AT_LOCAL_MAX_EVENT_IDX
};

struct at_local_tcp_send {
    uint16_t event_id;
    int16_t sock_fd;
    uint32_t send_data_addr;
    uint32_t send_data_len;
};

struct at_local_udp_send {
    uint16_t event_id;
    int16_t sock_fd;
    uint32_t send_data_addr;
    uint32_t send_data_len;
    struct sockaddr_in to;
    socklen_t tolen;
};

void cip_info_init(void);
void at_cip_ping(int argc, char **argv);
void at_cip_sta_ip(int argc, char **argv);
void at_cip_start(int argc, char **argv);
void at_cip_tcpopt(int argc, char **argv);
void at_cip_send(int argc, char **argv);
void at_cip_send_file(int argc, char **argv);
#if defined(CONFIG_ATCMD_SPI) || defined(VW553_GATEWAY_SPI)
void at_cip_recvdata(int argc, char **argv);
#endif
void at_cip_server(int argc, char **argv);
void at_cip_close(int argc, char **argv);
/* Close every listener and its accepted clients.  Used when the default vif
 * leaves SoftAP: those sockets cannot survive the STA switch, and the host's
 * per-port stop command may have lost the race with CWJAP. */
void at_cip_stop_all_listeners(void);
void at_cip_status(int argc, char **argv);
void at_cip_mode(int argc, char **argv);
void at_trans_interval(int argc, char **argv);
void at_cip_ip_addr_get(int argc, char **argv);
void cip_info_reset(void);
void at_cip_ap(int argc, char **argv);
void at_tuya_cap(int argc, char **argv);
void at_tuya_server(int argc, char **argv);
void at_tuya_close_ack(int argc, char **argv);
void at_tuya_state(int argc, char **argv);

#endif  /* __ATCMD_TCPIP_H__ */
