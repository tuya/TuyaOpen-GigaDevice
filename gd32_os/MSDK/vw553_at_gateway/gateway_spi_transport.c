#include "gateway_spi_transport.h"

#include "app_cfg.h"
#if defined(VW553_GATEWAY_DIAGNOSTICS) && VW553_GATEWAY_DIAGNOSTICS
#include "dbg_print.h"
#endif
#include "gd32vw55x.h"
#include "spi.h"
#if defined(__arm__)
#include "systime.h"
#endif
#include "wrapper_os.h"
#include "gateway_spi_protocol.h"

#include <stdbool.h>
#include <string.h>

#define GW_SPI_QUEUE_CAPACITY 8192U
#define GW_SPI_TASK_STACK 2048U
#define GW_SPI_TASK_PRIORITY OS_TASK_PRIORITY(7)
#define GW_SPI_REQUEST_PIN GPIO_PIN_3
#define GW_SPI_READY_PIN GPIO_PIN_4
#define GW_SPI_DMA_FRAMES 2U
#define GW_SPI_DMA_BYTES (GW_SPI_DMA_FRAMES * VW553_SPI_FRAME_SIZE)
#define GW_SPI_RX_INVALID_REARM_LIMIT 4U

typedef struct {
    uint8_t bytes[GW_SPI_QUEUE_CAPACITY];
    size_t head;
    size_t used;
} gateway_spi_queue_t;

static gateway_spi_queue_t s_tx_queue;
static os_mutex_t s_tx_lock;
static os_mutex_t s_tx_write_lock;
static uint32_t s_tx_generation;
static os_mutex_t s_rx_lock;
static os_sema_t s_rx_done;
static uint8_t *s_rx_target;
static size_t s_rx_target_len;
static volatile size_t s_rx_target_received;
static volatile int s_rx_result;
static volatile int s_running;
static volatile int s_reset_requested;
static unsigned s_invalid_rx_run;
static os_task_t s_task;
static vw553_spi_link_t s_link;
static uint8_t s_dma_rx[GW_SPI_DMA_FRAMES][VW553_SPI_FRAME_SIZE] __attribute__((aligned(4)));
static uint8_t s_dma_tx[GW_SPI_DMA_FRAMES][VW553_SPI_FRAME_SIZE] __attribute__((aligned(4)));
static spi_parameter_struct s_spi_cfg;
static gateway_spi_rx_can_accept_fn s_can_accept;
static gateway_spi_rx_fn s_receive;
static gateway_spi_reset_fn s_reset;

static void gateway_spi_prepare_tx_frame(unsigned index);
static void gateway_spi_prepare_both_tx_frames(void);
static void gateway_spi_dma_start(void);

static void set_ready(FlagStatus level)
{
#if !defined(VW553_GATEWAY_SPI_CS_ONLY) || !VW553_GATEWAY_SPI_CS_ONLY
    if (level == SET) gpio_bit_set(GPIOA, GW_SPI_READY_PIN);
    else gpio_bit_reset(GPIOA, GW_SPI_READY_PIN);
#else
    (void)level; /* PA4 is not configured or driven by CS-only transport. */
#endif
}

static uint32_t tick_ms(void)
{
    return sys_current_time_get();
}

static void poll_delay(void)
{
    /* This task runs above the AT command task. A busy-wait here starves the
     * command parser and makes AT+TY553XCAP? time out; sleep one tick so the
     * AT, lwIP and WiFi tasks can make progress between SPI windows. */
    sys_ms_sleep(1);
}

static size_t queue_copy_out(const gateway_spi_queue_t *queue, uint8_t *dst, size_t max_len)
{
    size_t count = queue->used < max_len ? queue->used : max_len;
    size_t first = GW_SPI_QUEUE_CAPACITY - queue->head;
    if (first > count) {
        first = count;
    }
    memcpy(dst, queue->bytes + queue->head, first);
    if (count > first) {
        memcpy(dst + first, queue->bytes, count - first);
    }
    return count;
}

static void queue_consume(gateway_spi_queue_t *queue, size_t len)
{
    if (len > queue->used) {
        len = queue->used;
    }
    queue->head = (queue->head + len) % GW_SPI_QUEUE_CAPACITY;
    queue->used -= len;
}

static void queue_write(gateway_spi_queue_t *queue, const uint8_t *src, size_t len)
{
    size_t tail = (queue->head + queue->used) % GW_SPI_QUEUE_CAPACITY;
    size_t first = GW_SPI_QUEUE_CAPACITY - tail;
    if (first > len) {
        first = len;
    }
    memcpy(queue->bytes + tail, src, first);
    if (len > first) {
        memcpy(queue->bytes, src + first, len - first);
    }
    queue->used += len;
}

static void gateway_spi_gpio_init(void)
{
    rcu_periph_clock_enable(RCU_GPIOA);

#if defined(VW553_GATEWAY_SPI_CS_ONLY) && VW553_GATEWAY_SPI_CS_ONLY
    gpio_mode_set(GPIOA, GPIO_MODE_INPUT, GPIO_PUPD_PULLUP, GW_SPI_REQUEST_PIN);
#else
    gpio_mode_set(GPIOA, GPIO_MODE_INPUT, GPIO_PUPD_PULLDOWN, GW_SPI_REQUEST_PIN);
    gpio_mode_set(GPIOA, GPIO_MODE_OUTPUT, GPIO_PUPD_NONE, GW_SPI_READY_PIN);
    gpio_output_options_set(GPIOA, GPIO_OTYPE_PP, GPIO_OSPEED_25MHZ, GW_SPI_READY_PIN);
    gpio_bit_reset(GPIOA, GW_SPI_READY_PIN);
#endif
}

static void gateway_spi_hw_init(void)
{
    dma_single_data_parameter_struct dma_cfg;
    uint32_t spi_pins = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2;
#if defined(VW553_GATEWAY_SPI_DESK_BUDDY_PINS) && VW553_GATEWAY_SPI_DESK_BUDDY_PINS
    spi_pins = GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_2;
#endif
#if defined(VW553_GATEWAY_SPI_CS_ONLY) && VW553_GATEWAY_SPI_CS_ONLY
    spi_pins |= GW_SPI_REQUEST_PIN;
#endif

    rcu_periph_clock_enable(RCU_GPIOA);
    rcu_periph_clock_enable(RCU_SPI);
    rcu_periph_clock_enable(RCU_DMA);
    gpio_af_set(GPIOA, GPIO_AF_5, spi_pins);
#if defined(VW553_GATEWAY_SPI_DESK_BUDDY_PINS) && VW553_GATEWAY_SPI_DESK_BUDDY_PINS
    gpio_af_set(GPIOA, GPIO_AF_2, GPIO_PIN_4);
    gpio_af_set(GPIOA, GPIO_AF_4, GPIO_PIN_5);
#endif
    gpio_mode_set(GPIOA, GPIO_MODE_AF, GPIO_PUPD_NONE, spi_pins);
    gpio_output_options_set(GPIOA, GPIO_OTYPE_PP, GPIO_OSPEED_25MHZ, spi_pins);
#if defined(VW553_GATEWAY_SPI_CS_ONLY) && VW553_GATEWAY_SPI_CS_ONLY
    gpio_mode_set(GPIOA, GPIO_MODE_AF, GPIO_PUPD_PULLUP, GW_SPI_REQUEST_PIN);
#endif

    spi_deinit();
    spi_struct_para_init(&s_spi_cfg);
    s_spi_cfg.trans_mode = SPI_TRANSMODE_FULLDUPLEX;
    s_spi_cfg.device_mode = SPI_SLAVE;
    s_spi_cfg.frame_size = SPI_FRAMESIZE_8BIT;
    s_spi_cfg.clock_polarity_phase = SPI_CK_PL_LOW_PH_1EDGE;
    s_spi_cfg.prescale = SPI_PSC_4;
    s_spi_cfg.endian = SPI_ENDIAN_MSB;
#if defined(VW553_GATEWAY_SPI_CS_ONLY) && VW553_GATEWAY_SPI_CS_ONLY
    s_spi_cfg.nss = SPI_NSS_HARD;
#else
    s_spi_cfg.nss = SPI_NSS_SOFT;
#endif
    spi_init(&s_spi_cfg);
    spi_nss_internal_low();
    spi_enable();

    dma_single_data_para_struct_init(&dma_cfg);
    dma_cfg.periph_addr = (uint32_t)&SPI_DATA;
    dma_cfg.periph_memory_width = DMA_PERIPH_WIDTH_8BIT;
    dma_cfg.priority = DMA_PRIORITY_HIGH;
    dma_cfg.number = GW_SPI_DMA_BYTES;
    dma_cfg.periph_inc = DMA_PERIPH_INCREASE_DISABLE;
    dma_cfg.memory_inc = DMA_MEMORY_INCREASE_ENABLE;
    dma_cfg.circular_mode = DMA_CIRCULAR_MODE_ENABLE;
    dma_deinit(SPI_RX_DMA_CH);
    dma_cfg.direction = DMA_PERIPH_TO_MEMORY;
    dma_cfg.memory0_addr = (uint32_t)s_dma_rx[0];
    dma_single_data_mode_init(SPI_RX_DMA_CH, &dma_cfg);
    dma_channel_subperipheral_select(SPI_RX_DMA_CH, DMA_SUBPERI3);
    dma_deinit(SPI_TX_DMA_CH);
    dma_cfg.direction = DMA_MEMORY_TO_PERIPH;
    dma_cfg.memory0_addr = (uint32_t)s_dma_tx[0];
    dma_single_data_mode_init(SPI_TX_DMA_CH, &dma_cfg);
    dma_channel_subperipheral_select(SPI_TX_DMA_CH, DMA_SUBPERI3);
    dma_interrupt_disable(SPI_RX_DMA_CH, DMA_INT_FTF);
    dma_interrupt_disable(SPI_TX_DMA_CH, DMA_INT_FTF);
}

static void gateway_spi_hw_reset(void)
{
    spi_dma_disable(SPI_DMA_RECEIVE);
    spi_dma_disable(SPI_DMA_TRANSMIT);
    dma_channel_disable(SPI_RX_DMA_CH);
    dma_channel_disable(SPI_TX_DMA_CH);
    spi_disable();
    spi_rx_flush();
    spi_deinit();
    spi_init(&s_spi_cfg);
    spi_nss_internal_low();
    spi_crc_error_clear();
    spi_rx_flush();
    spi_enable();
    gateway_spi_prepare_both_tx_frames();
    gateway_spi_dma_start();
}

static void gateway_spi_dma_start(void)
{
    spi_disable();
    spi_rx_flush();
    spi_crc_error_clear();
    dma_channel_disable(SPI_RX_DMA_CH);
    dma_channel_disable(SPI_TX_DMA_CH);
    spi_dma_disable(SPI_DMA_RECEIVE);
    spi_dma_disable(SPI_DMA_TRANSMIT);
    dma_interrupt_flag_clear(SPI_RX_DMA_CH, DMA_INT_FLAG_HTF);
    dma_interrupt_flag_clear(SPI_RX_DMA_CH, DMA_INT_FLAG_FTF);
    dma_interrupt_flag_clear(SPI_TX_DMA_CH, DMA_INT_FLAG_HTF);
    dma_interrupt_flag_clear(SPI_TX_DMA_CH, DMA_INT_FLAG_FTF);
    dma_memory_address_config(SPI_RX_DMA_CH, DMA_MEMORY_0, (uint32_t)s_dma_rx[0]);
    dma_memory_address_config(SPI_TX_DMA_CH, DMA_MEMORY_0, (uint32_t)s_dma_tx[0]);
    dma_transfer_number_config(SPI_RX_DMA_CH, GW_SPI_DMA_BYTES);
    dma_transfer_number_config(SPI_TX_DMA_CH, GW_SPI_DMA_BYTES);
    dma_memory_address_generation_config(SPI_RX_DMA_CH, DMA_MEMORY_INCREASE_ENABLE);
    dma_memory_address_generation_config(SPI_TX_DMA_CH, DMA_MEMORY_INCREASE_ENABLE);
    dma_channel_enable(SPI_RX_DMA_CH);
    dma_channel_enable(SPI_TX_DMA_CH);
    spi_dma_enable(SPI_DMA_RECEIVE);
    spi_dma_enable(SPI_DMA_TRANSMIT);
    spi_enable();
}

static void transport_reset_session(void)
{
    sys_mutex_get(&s_tx_lock);
    memset(&s_tx_queue, 0, sizeof(s_tx_queue));
    s_tx_generation++;
    sys_mutex_put(&s_tx_lock);
    sys_mutex_get(&s_rx_lock);
    s_rx_target = NULL;
    s_rx_target_received = 0;
    s_rx_result = -1;
    sys_sema_up(&s_rx_done);
    sys_mutex_put(&s_rx_lock);
    if (s_reset != NULL) {
        s_reset();
    }
}

static int transport_can_accept(size_t len)
{
    int can_accept;

    sys_mutex_get(&s_rx_lock);
    if (s_rx_target != NULL) {
        can_accept = (s_rx_target_len - s_rx_target_received) >= len;
        sys_mutex_put(&s_rx_lock);
        return can_accept;
    }
    sys_mutex_put(&s_rx_lock);
    return s_can_accept == NULL || s_can_accept(len);
}

static void transport_deliver(const uint8_t *data, size_t len)
{
    size_t copied = 0;

    sys_mutex_get(&s_rx_lock);
    if (s_rx_target != NULL) {
        size_t remaining = s_rx_target_len - s_rx_target_received;
        copied = remaining < len ? remaining : len;
        memcpy(s_rx_target + s_rx_target_received, data, copied);
        s_rx_target_received += copied;
        if (s_rx_target_received == s_rx_target_len) {
            s_rx_result = 0;
            sys_sema_up(&s_rx_done);
        }
    }
    sys_mutex_put(&s_rx_lock);

    if (copied < len && s_receive != NULL) {
        s_receive(data + copied, len - copied);
    }
}

static void gateway_spi_prepare_tx_frame(unsigned index)
{
    uint8_t tx_stream[VW553_SPI_PAYLOAD_SIZE];
    size_t tx_stream_len = 0U;

    if (index >= GW_SPI_DMA_FRAMES || s_link.pending_valid) {
        return;
    }
#if defined(VW553_GATEWAY_SPI_CS_ONLY) && VW553_GATEWAY_SPI_CS_ONLY
    if (s_link.established && spi_nss_status_get() == RESET) {
        return;
    }
#endif
    if (s_link.hello_received && s_link.established) {
        sys_mutex_get(&s_tx_lock);
        tx_stream_len = queue_copy_out(&s_tx_queue, tx_stream, sizeof(tx_stream));
        sys_mutex_put(&s_tx_lock);
    }
    if (vw553_spi_link_prepare(&s_link, tx_stream, tx_stream_len, s_dma_tx[index]) != 0) {
        return;
    }
}

static void gateway_spi_prepare_both_tx_frames(void)
{
    gateway_spi_prepare_tx_frame(0U);
    memcpy(s_dma_tx[1], s_dma_tx[0], VW553_SPI_FRAME_SIZE);
}

static void gateway_spi_process_rx_frame(uint8_t index, unsigned *diag_frames)
{
    const uint8_t *incoming;
    uint16_t incoming_len;
    uint16_t previous_pending_len;
    bool had_pending;
    bool accept_payload;
    bool was_established;
    vw553_spi_rx_result_t rx_result;

    if (index >= GW_SPI_DMA_FRAMES) {
        return;
    }
#if defined(VW553_GATEWAY_DIAGNOSTICS) && VW553_GATEWAY_DIAGNOSTICS
    if (++(*diag_frames) <= 3U) {
        app_print("SPI_FRAME n=%u h=%02x%02x%02x%02x%02x%02x%02x%02x\r\n",
                  *diag_frames, s_dma_rx[index][0], s_dma_rx[index][1], s_dma_rx[index][2],
                  s_dma_rx[index][3], s_dma_rx[index][4], s_dma_rx[index][5],
                  s_dma_rx[index][6], s_dma_rx[index][7]);
    }
#endif
    if (vw553_spi_frame_decode(s_dma_rx[index], &(uint8_t){0}, &(uint16_t){0},
                               &(uint16_t){0}, &incoming, &incoming_len) != 0) {
        if (++s_invalid_rx_run >= GW_SPI_RX_INVALID_REARM_LIMIT) {
            s_invalid_rx_run = 0U;
            vw553_spi_link_init(&s_link);
            transport_reset_session();
            gateway_spi_hw_reset();
#if defined(VW553_GATEWAY_DIAGNOSTICS) && VW553_GATEWAY_DIAGNOSTICS
            app_print("SPI_RX_REARM ms=%u\r\n", (unsigned)tick_ms());
#endif
        }
        return;
    }
    s_invalid_rx_run = 0U;
    accept_payload = (incoming_len == 0U) || transport_can_accept(incoming_len);
    had_pending = s_link.pending_valid;
    previous_pending_len = s_link.pending_len;
    was_established = s_link.established;
    rx_result = vw553_spi_link_receive(&s_link, s_dma_rx[index], accept_payload,
                                       &incoming, &incoming_len);
    if (rx_result == VW553_SPI_RX_RESYNC) {
        transport_reset_session();
        gateway_spi_prepare_both_tx_frames();
        return;
    }
    if (rx_result == VW553_SPI_RX_ACCEPTED) {
        transport_deliver(incoming, incoming_len);
    }
    if (had_pending && !s_link.pending_valid && previous_pending_len != 0U) {
        sys_mutex_get(&s_tx_lock);
        queue_consume(&s_tx_queue, previous_pending_len);
        sys_mutex_put(&s_tx_lock);
#if defined(VW553_GATEWAY_DIAGNOSTICS) && VW553_GATEWAY_DIAGNOSTICS
        if (previous_pending_len < VW553_SPI_PAYLOAD_SIZE) {
            app_print("SPI_TX_TAIL_ACK ms=%u next=%u len=%u\r\n",
                      (unsigned)tick_ms(), s_link.tx_next, previous_pending_len);
        }
#endif
    }
    if (!s_link.established || (!was_established && s_link.established)) {
        gateway_spi_prepare_both_tx_frames();
    } else {
        gateway_spi_prepare_tx_frame(index);
    }
}

static void gateway_spi_task(void *arg)
{
    unsigned diag_frames = 0U;

    (void)arg;
    while (s_running) {
        if (s_reset_requested) {
            s_reset_requested = 0;
            vw553_spi_link_init(&s_link);
            transport_reset_session();
            gateway_spi_hw_reset();
            continue;
        }

        bool processed = false;
        /* Poll raw DMA flags, not interrupt flags: this transport intentionally
         * leaves DMA IRQs disabled, while dma_interrupt_flag_get() also checks
         * the interrupt-enable bit and therefore always returns RESET here. */
        if (dma_flag_get(SPI_RX_DMA_CH, DMA_INTF_HTFIF) != RESET) {
            dma_flag_clear(SPI_RX_DMA_CH, DMA_INTF_HTFIF);
            gateway_spi_process_rx_frame(0U, &diag_frames);
            processed = true;
        }
        if (dma_flag_get(SPI_RX_DMA_CH, DMA_INTF_FTFIF) != RESET) {
            dma_flag_clear(SPI_RX_DMA_CH, DMA_INTF_FTFIF);
            gateway_spi_process_rx_frame(1U, &diag_frames);
            processed = true;
        }
        dma_flag_clear(SPI_TX_DMA_CH, DMA_INTF_HTFIF);
        dma_flag_clear(SPI_TX_DMA_CH, DMA_INTF_FTFIF);
        if (!processed) {
            poll_delay();
        }
    }

    sys_task_delete(NULL);
}

int gateway_spi_transport_init(gateway_spi_rx_can_accept_fn can_accept,
                               gateway_spi_rx_fn receive,
                               gateway_spi_reset_fn reset)
{
    int ret;

    memset(&s_tx_queue, 0, sizeof(s_tx_queue));
    s_can_accept = can_accept;
    s_receive = receive;
    s_reset = reset;
    vw553_spi_link_init(&s_link);

    ret = sys_mutex_init(&s_tx_lock);
    if (ret != 0) {
        return ret;
    }
    ret = sys_mutex_init(&s_tx_write_lock);
    if (ret != 0) {
        return ret;
    }
    ret = sys_mutex_init(&s_rx_lock);
    if (ret != 0) {
        return ret;
    }
    ret = sys_sema_init(&s_rx_done, 0);
    if (ret != 0) {
        return ret;
    }
    gateway_spi_gpio_init();
    gateway_spi_hw_init();
    gateway_spi_prepare_both_tx_frames();
    gateway_spi_dma_start();
    s_running = 1;
    s_task = sys_task_create_dynamic((const uint8_t *)"GW_SPI", GW_SPI_TASK_STACK,
                                     GW_SPI_TASK_PRIORITY, gateway_spi_task, NULL);
    if (s_task == NULL) {
        s_running = 0;
        return -1;
    }
    return 0;
}

void gateway_spi_transport_deinit(void)
{
    s_running = 0;
    set_ready(RESET);
    spi_dma_disable(SPI_DMA_RECEIVE);
    spi_dma_disable(SPI_DMA_TRANSMIT);
    dma_channel_disable(SPI_RX_DMA_CH);
    dma_channel_disable(SPI_TX_DMA_CH);
    sys_mutex_get(&s_rx_lock);
    s_rx_target = NULL;
    s_rx_result = -1;
    sys_sema_up(&s_rx_done);
    sys_mutex_put(&s_rx_lock);
}

int gateway_spi_transport_write(const uint8_t *data, size_t len)
{
    size_t offset = 0;
    uint32_t start = tick_ms();
    uint32_t generation;

    if (data == NULL || len == 0) {
        return -1;
    }
    sys_mutex_get(&s_tx_write_lock);
    sys_mutex_get(&s_tx_lock);
    generation = s_tx_generation;
    sys_mutex_put(&s_tx_lock);
    while (offset < len) {
        sys_mutex_get(&s_tx_lock);
        if (generation != s_tx_generation) {
            sys_mutex_put(&s_tx_lock);
            sys_mutex_put(&s_tx_write_lock);
            return -1;
        }
        if (s_tx_queue.used < GW_SPI_QUEUE_CAPACITY) {
            size_t chunk = GW_SPI_QUEUE_CAPACITY - s_tx_queue.used;
            if (chunk > len - offset) {
                chunk = len - offset;
            }
            queue_write(&s_tx_queue, data + offset, chunk);
            sys_mutex_put(&s_tx_lock);
            offset += chunk;
            continue;
        }
        sys_mutex_put(&s_tx_lock);
        if (!s_running || (uint32_t)(tick_ms() - start) >= GW_SPI_WAIT_MS) {
            s_reset_requested = 1;
            sys_mutex_put(&s_tx_write_lock);
            return -1;
        }
        sys_ms_sleep(1);
    }
    sys_mutex_put(&s_tx_write_lock);
    return 0;
}

int gateway_spi_transport_arm_rx(uint8_t *data, size_t len)
{
    if (data == NULL || len == 0) {
        return -1;
    }
    while (sys_sema_down(&s_rx_done, 1) == OS_OK) {
        /* Discard a stale completion from a timed-out previous receive. */
    }
    sys_mutex_get(&s_rx_lock);
    if (s_rx_target != NULL) {
        sys_mutex_put(&s_rx_lock);
        return -1;
    }
    s_rx_target = data;
    s_rx_target_len = len;
    s_rx_target_received = 0;
    s_rx_result = 0;
    sys_mutex_put(&s_rx_lock);
    return 0;
}

int gateway_spi_transport_wait_rx(uint32_t timeout_ms)
{
    int ret = sys_sema_down(&s_rx_done, (int32_t)timeout_ms);
    sys_mutex_get(&s_rx_lock);
    if (ret == 0) {
        ret = s_rx_result;
        s_rx_target = NULL;
    } else {
        s_rx_target = NULL;
        ret = -1;
    }
    sys_mutex_put(&s_rx_lock);
    if (ret != 0) {
        s_reset_requested = 1;
    }
    return ret;
}

int gateway_spi_transport_wait_idle(uint32_t timeout_ms)
{
    uint32_t start = tick_ms();
    for (;;) {
        int idle;
        sys_mutex_get(&s_tx_lock);
        idle = (s_tx_queue.used == 0);
        sys_mutex_put(&s_tx_lock);
        sys_enter_critical();
        idle = idle && !s_link.pending_valid;
        sys_exit_critical();
        if (idle) {
            return 0;
        }
        if ((uint32_t)(tick_ms() - start) >= timeout_ms) {
            return -1;
        }
        sys_ms_sleep(1);
    }
}
