#ifndef GATEWAY_TX_QUEUE_H
#define GATEWAY_TX_QUEUE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct gateway_tx_queue_frame {
    struct gateway_tx_queue_frame *next;
    uint8_t *data;
    uint32_t length;
    uint32_t sent;
} gateway_tx_queue_frame_t;

typedef struct {
    gateway_tx_queue_frame_t *head;
    gateway_tx_queue_frame_t *tail;
    uint32_t queued_bytes;
    uint32_t queued_frames;
} gateway_tx_queue_t;

typedef struct {
    uint32_t max_frames;
    uint32_t max_bytes;
    uint32_t global_max_bytes;
} gateway_tx_queue_limits_t;

typedef struct {
    void *(*alloc)(size_t size);
    void (*free)(void *pointer);
} gateway_tx_queue_allocator_t;

typedef enum {
    GATEWAY_TX_SEND_SENT,
    GATEWAY_TX_SEND_WOULD_BLOCK,
    GATEWAY_TX_SEND_ERROR,
} gateway_tx_send_result_t;

typedef enum {
    GATEWAY_TX_DRAIN_EMPTY,
    GATEWAY_TX_DRAIN_PENDING,
    GATEWAY_TX_DRAIN_ERROR,
} gateway_tx_drain_result_t;

typedef gateway_tx_send_result_t (*gateway_tx_queue_send_fn)(
    void *context, const uint8_t *data, uint32_t length, uint32_t *sent, int *error);

void gateway_tx_queue_init(gateway_tx_queue_t *queue);
bool gateway_tx_queue_push(gateway_tx_queue_t *queue, uint8_t *data, uint32_t length,
                           const gateway_tx_queue_limits_t *limits, uint32_t *global_queued_bytes,
                           const gateway_tx_queue_allocator_t *allocator);
bool gateway_tx_queue_has_pending(const gateway_tx_queue_t *queue);
gateway_tx_drain_result_t gateway_tx_queue_drain(gateway_tx_queue_t *queue,
                                                 gateway_tx_queue_send_fn send_fn, void *context,
                                                 const gateway_tx_queue_allocator_t *allocator,
                                                 uint32_t *global_queued_bytes);
void gateway_tx_queue_clear(gateway_tx_queue_t *queue, uint32_t *global_queued_bytes,
                            const gateway_tx_queue_allocator_t *allocator);

#endif
