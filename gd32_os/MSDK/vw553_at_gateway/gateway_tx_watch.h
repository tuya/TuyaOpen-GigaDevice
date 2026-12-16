#ifndef GATEWAY_TX_WATCH_H
#define GATEWAY_TX_WATCH_H

#include <stdbool.h>
#include <stdint.h>

#define GATEWAY_TX_IDLE_MS 5000U
#define GATEWAY_TX_HARD_MS 8000U

typedef struct {
    uint32_t last_write, last_progress, ack, retry_until, written;
    unsigned retries;
    bool sampled;
} gateway_tx_watch_t;

static inline void gateway_tx_written(gateway_tx_watch_t *w, uint32_t now, uint32_t bytes)
{
    w->last_write = w->last_progress = now;
    w->written += bytes;
    w->sampled = false;
    w->retry_until = w->retries = 0;
}

/* Deadlines are offsets from the last successful write, not absolute ticks.
 * Repeated samples of the same retransmission cannot extend the deadline. */
static inline void gateway_tx_sample(gateway_tx_watch_t *w, uint32_t now, uint32_t ack,
                                     unsigned retries, uint32_t remaining_ms)
{
    if (w->sampled && (int32_t)(ack - w->ack) > 0) {
        w->last_progress = now;
        w->retry_until = w->retries = 0;
    }
    w->sampled = true;
    w->ack = ack;
    if (retries && retries != w->retries && remaining_ms) {
        uint32_t age = now - w->last_write;
        uint32_t room = age < GATEWAY_TX_HARD_MS ? GATEWAY_TX_HARD_MS - age : 0U;
        w->retry_until = age + (remaining_ms < room ? remaining_ms : room);
    }
    if (!retries) w->retry_until = 0;
    w->retries = retries;
}

static inline bool gateway_tx_expired(const gateway_tx_watch_t *w, uint32_t now, uint32_t idle_ms)
{
    uint32_t age = now - w->last_write;
    return age >= GATEWAY_TX_HARD_MS || (now - w->last_progress >= idle_ms && age >= w->retry_until);
}
#endif
