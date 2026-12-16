#include "../gateway_tx_watch.h"
#include <assert.h>

int main(void)
{
    gateway_tx_watch_t w = {0};
    gateway_tx_written(&w, 0, 1024);
    assert(!gateway_tx_expired(&w, 4999, GATEWAY_TX_IDLE_MS));
    assert(gateway_tx_expired(&w, 5000, GATEWAY_TX_IDLE_MS));

    /* Re-sampling the same retry must not extend the grace period. */
    gateway_tx_sample(&w, 1000, 22545, 0, 0);
    gateway_tx_sample(&w, 2000, 22545, 1, 5000);
    gateway_tx_sample(&w, 5000, 22545, 1, 5000);
    assert(!gateway_tx_expired(&w, 6999, GATEWAY_TX_IDLE_MS));
    assert(gateway_tx_expired(&w, 7000, GATEWAY_TX_IDLE_MS));
    gateway_tx_sample(&w, 7000, 22545, 2, 9000);
    assert(!gateway_tx_expired(&w, 7999, GATEWAY_TX_IDLE_MS));
    assert(gateway_tx_expired(&w, 8000, GATEWAY_TX_IDLE_MS));

    /* Forward ACK across wrap buys idle time but cannot move the hard cap. */
    uint32_t start = UINT32_MAX - 4000U;
    gateway_tx_written(&w, start, 512);
    assert(w.written == 1536 && w.retry_until == 0);
    gateway_tx_sample(&w, start + 1000U, UINT32_MAX - 99U, 0, 0);
    gateway_tx_sample(&w, start + 4500U, 120, 0, 0);
    assert(!gateway_tx_expired(&w, start + 7999U, GATEWAY_TX_IDLE_MS));
    assert(gateway_tx_expired(&w, start + 8000U, GATEWAY_TX_IDLE_MS));
    return 0;
}
