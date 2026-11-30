#include "gateway_tx_queue.h"

#include <string.h>

void gateway_tx_queue_init(gateway_tx_queue_t *queue)
{
    if (queue != NULL) {
        memset(queue, 0, sizeof(*queue));
    }
}

bool gateway_tx_queue_push(gateway_tx_queue_t *queue, uint8_t *data, uint32_t length,
                           const gateway_tx_queue_limits_t *limits, uint32_t *global_queued_bytes,
                           const gateway_tx_queue_allocator_t *allocator)
{
    if (queue == NULL || data == NULL || length == 0U || limits == NULL ||
        global_queued_bytes == NULL || allocator == NULL || allocator->alloc == NULL ||
        allocator->free == NULL) {
        return false;
    }
    if (queue->queued_frames >= limits->max_frames ||
        queue->queued_bytes > limits->max_bytes ||
        length > limits->max_bytes - queue->queued_bytes ||
        *global_queued_bytes > limits->global_max_bytes ||
        length > limits->global_max_bytes - *global_queued_bytes) {
        return false;
    }

    gateway_tx_queue_frame_t *frame = allocator->alloc(sizeof(*frame));
    if (frame == NULL) {
        return false;
    }
    memset(frame, 0, sizeof(*frame));
    frame->data = data;
    frame->length = length;

    if (queue->tail == NULL) {
        queue->head = frame;
    } else {
        queue->tail->next = frame;
    }
    queue->tail = frame;
    queue->queued_bytes += length;
    queue->queued_frames++;
    *global_queued_bytes += length;
    return true;
}

bool gateway_tx_queue_has_pending(const gateway_tx_queue_t *queue)
{
    return queue != NULL && queue->head != NULL;
}

gateway_tx_drain_result_t gateway_tx_queue_drain(gateway_tx_queue_t *queue,
                                                 gateway_tx_queue_send_fn send_fn, void *context,
                                                 const gateway_tx_queue_allocator_t *allocator,
                                                 uint32_t *global_queued_bytes)
{
    if (queue == NULL || send_fn == NULL || allocator == NULL || allocator->free == NULL ||
        global_queued_bytes == NULL) {
        return GATEWAY_TX_DRAIN_ERROR;
    }

    while (queue->head != NULL) {
        gateway_tx_queue_frame_t *frame = queue->head;
        if (frame->data == NULL || frame->sent >= frame->length) {
            return GATEWAY_TX_DRAIN_ERROR;
        }

        uint32_t sent = 0U;
        int error = 0;
        gateway_tx_send_result_t result = send_fn(context, frame->data + frame->sent,
                                                  frame->length - frame->sent, &sent, &error);
        (void)error;
        if (result == GATEWAY_TX_SEND_WOULD_BLOCK) {
            return GATEWAY_TX_DRAIN_PENDING;
        }
        if (result != GATEWAY_TX_SEND_SENT || sent == 0U ||
            sent > frame->length - frame->sent) {
            return GATEWAY_TX_DRAIN_ERROR;
        }
        frame->sent += sent;
        if (frame->sent < frame->length) {
            continue;
        }

        gateway_tx_queue_frame_t *completed = frame;
        queue->head = completed->next;
        if (queue->head == NULL) {
            queue->tail = NULL;
        }
        queue->queued_bytes -= completed->length;
        queue->queued_frames--;
        *global_queued_bytes -= completed->length;
        allocator->free(completed->data);
        allocator->free(completed);
    }
    return GATEWAY_TX_DRAIN_EMPTY;
}

void gateway_tx_queue_clear(gateway_tx_queue_t *queue, uint32_t *global_queued_bytes,
                            const gateway_tx_queue_allocator_t *allocator)
{
    if (queue == NULL) {
        return;
    }
    if (global_queued_bytes != NULL && allocator != NULL && allocator->free != NULL) {
        if (*global_queued_bytes >= queue->queued_bytes) {
            *global_queued_bytes -= queue->queued_bytes;
        } else {
            *global_queued_bytes = 0U;
        }
    }

    gateway_tx_queue_frame_t *frame = queue->head;
    while (frame != NULL) {
        gateway_tx_queue_frame_t *next = frame->next;
        if (allocator != NULL && allocator->free != NULL) {
            allocator->free(frame->data);
            allocator->free(frame);
        }
        frame = next;
    }
    gateway_tx_queue_init(queue);
}
