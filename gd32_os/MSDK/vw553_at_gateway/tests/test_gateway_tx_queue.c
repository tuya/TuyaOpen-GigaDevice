#include "gateway_tx_queue.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_OUTPUT_CAPACITY 40000U
#define TEST_MAX_FRAMES       8U
#define TEST_MAX_BYTES        16384U
#define TEST_GLOBAL_MAX_BYTES 32768U

typedef struct {
    uint8_t output[TEST_OUTPUT_CAPACITY];
    uint32_t output_length;
    uint32_t max_chunk;
    uint32_t budget;
    uint32_t would_block_calls;
    bool fail;
    bool capture_output;
} fake_send_t;

static unsigned live_allocations;
static bool fail_next_allocation;

static void *tracked_alloc(size_t size)
{
    if (fail_next_allocation) {
        fail_next_allocation = false;
        return NULL;
    }
    void *pointer = malloc(size);
    if (pointer != NULL) {
        live_allocations++;
    }
    return pointer;
}

static void tracked_free(void *pointer)
{
    if (pointer != NULL) {
        assert(live_allocations != 0U);
        live_allocations--;
    }
    free(pointer);
}

static const gateway_tx_queue_allocator_t allocator = {
    .alloc = tracked_alloc,
    .free = tracked_free,
};

static const gateway_tx_queue_limits_t limits = {
    .max_frames = TEST_MAX_FRAMES,
    .max_bytes = TEST_MAX_BYTES,
    .global_max_bytes = TEST_GLOBAL_MAX_BYTES,
};

static uint8_t *make_frame(uint32_t length, uint8_t tag)
{
    uint8_t *data = tracked_alloc(length);
    assert(data != NULL);
    for (uint32_t i = 0U; i < length; ++i) {
        data[i] = (uint8_t)(tag + (uint8_t)i);
    }
    return data;
}

static gateway_tx_send_result_t fake_send(void *context, const uint8_t *data, uint32_t length,
                                          uint32_t *sent, int *error)
{
    fake_send_t *fake = context;
    if (fake->would_block_calls != 0U) {
        fake->would_block_calls--;
        return GATEWAY_TX_SEND_WOULD_BLOCK;
    }
    if (fake->fail) {
        if (error != NULL) {
            *error = EIO;
        }
        return GATEWAY_TX_SEND_ERROR;
    }
    if (fake->budget == 0U) {
        return GATEWAY_TX_SEND_WOULD_BLOCK;
    }

    uint32_t chunk = length;
    if (chunk > fake->max_chunk) {
        chunk = fake->max_chunk;
    }
    if (chunk > fake->budget) {
        chunk = fake->budget;
    }
    assert(chunk != 0U);
    if (fake->capture_output) {
        assert(fake->output_length + chunk <= sizeof(fake->output));
        memcpy(fake->output + fake->output_length, data, chunk);
    }
    fake->output_length += chunk;
    fake->budget -= chunk;
    *sent = chunk;
    return GATEWAY_TX_SEND_SENT;
}

static void reset_fake(fake_send_t *fake)
{
    memset(fake, 0, sizeof(*fake));
    fake->max_chunk = UINT32_MAX;
    fake->budget = UINT32_MAX;
    fake->capture_output = true;
}

static void assert_frame_pattern(const uint8_t *output, uint32_t length, uint8_t tag)
{
    for (uint32_t i = 0U; i < length; ++i) {
        assert(output[i] == (uint8_t)(tag + (uint8_t)i));
    }
}

static void queue_full_rejects_then_admits_control_frame(void)
{
    gateway_tx_queue_t queue;
    gateway_tx_queue_init(&queue);
    uint32_t global_bytes = 0U;

    for (uint32_t i = 0U; i < TEST_MAX_FRAMES; ++i) {
        assert(gateway_tx_queue_push(&queue, make_frame(2048U, (uint8_t)i), 2048U, &limits,
                                     &global_bytes, &allocator));
    }
    assert(queue.queued_frames == TEST_MAX_FRAMES);
    assert(queue.queued_bytes == TEST_MAX_BYTES);
    assert(global_bytes == TEST_MAX_BYTES);

    uint8_t *control = make_frame(29U, UINT8_C(0x80));
    assert(!gateway_tx_queue_push(&queue, control, 29U, &limits, &global_bytes, &allocator));
    assert(queue.queued_frames == TEST_MAX_FRAMES);
    assert(global_bytes == TEST_MAX_BYTES);

    fake_send_t fake;
    reset_fake(&fake);
    fake.max_chunk = 333U;
    fake.budget = 2048U;
    assert(gateway_tx_queue_drain(&queue, fake_send, &fake, &allocator, &global_bytes) ==
           GATEWAY_TX_DRAIN_PENDING);
    assert(fake.output_length == 2048U);
    assert_frame_pattern(fake.output, 2048U, 0U);
    assert(queue.queued_frames == TEST_MAX_FRAMES - 1U);
    assert(queue.queued_bytes == TEST_MAX_BYTES - 2048U);
    assert(global_bytes == TEST_MAX_BYTES - 2048U);

    assert(gateway_tx_queue_push(&queue, control, 29U, &limits, &global_bytes, &allocator));
    assert(queue.queued_frames == TEST_MAX_FRAMES);
    assert(queue.queued_bytes == TEST_MAX_BYTES - 2048U + 29U);

    fake.budget = UINT32_MAX;
    assert(gateway_tx_queue_drain(&queue, fake_send, &fake, &allocator, &global_bytes) ==
           GATEWAY_TX_DRAIN_EMPTY);
    assert(queue.queued_frames == 0U && queue.queued_bytes == 0U);
    assert(global_bytes == 0U);
    assert(live_allocations == 0U);
}

static void partial_send_preserves_offset_and_order(void)
{
    gateway_tx_queue_t queue;
    gateway_tx_queue_init(&queue);
    uint32_t global_bytes = 0U;
    assert(gateway_tx_queue_push(&queue, make_frame(2048U, 0x10), 2048U, &limits,
                                 &global_bytes, &allocator));
    assert(gateway_tx_queue_push(&queue, make_frame(777U, 0x40), 777U, &limits,
                                 &global_bytes, &allocator));

    fake_send_t fake;
    reset_fake(&fake);
    fake.max_chunk = 257U;
    fake.budget = 1000U;
    assert(gateway_tx_queue_drain(&queue, fake_send, &fake, &allocator, &global_bytes) ==
           GATEWAY_TX_DRAIN_PENDING);
    assert(queue.head != NULL && queue.head->sent == 1000U);
    assert(fake.output_length == 1000U);

    fake.budget = UINT32_MAX;
    assert(gateway_tx_queue_drain(&queue, fake_send, &fake, &allocator, &global_bytes) ==
           GATEWAY_TX_DRAIN_EMPTY);
    assert(fake.output_length == 2048U + 777U);
    assert_frame_pattern(fake.output, 2048U, 0x10);
    assert_frame_pattern(fake.output + 2048U, 777U, 0x40);
    assert(global_bytes == 0U);
    assert(live_allocations == 0U);
}

static void repeated_would_block_keeps_frame_until_recovery(void)
{
    gateway_tx_queue_t queue;
    gateway_tx_queue_init(&queue);
    uint32_t global_bytes = 0U;
    assert(gateway_tx_queue_push(&queue, make_frame(2048U, 0x20), 2048U, &limits,
                                 &global_bytes, &allocator));

    fake_send_t fake;
    reset_fake(&fake);
    fake.would_block_calls = 5U;
    for (unsigned i = 0U; i < 5U; ++i) {
        assert(gateway_tx_queue_drain(&queue, fake_send, &fake, &allocator, &global_bytes) ==
               GATEWAY_TX_DRAIN_PENDING);
        assert(queue.queued_frames == 1U && queue.head->sent == 0U && fake.output_length == 0U);
    }
    assert(gateway_tx_queue_drain(&queue, fake_send, &fake, &allocator, &global_bytes) ==
           GATEWAY_TX_DRAIN_EMPTY);
    assert(fake.output_length == 2048U);
    assert_frame_pattern(fake.output, 2048U, 0x20);
    assert(global_bytes == 0U);
    assert(live_allocations == 0U);
}

static void allocation_failure_is_atomic(void)
{
    gateway_tx_queue_t queue;
    gateway_tx_queue_init(&queue);
    uint32_t global_bytes = 0U;
    uint8_t *data = make_frame(29U, 0x30);
    fail_next_allocation = true;
    assert(!gateway_tx_queue_push(&queue, data, 29U, &limits, &global_bytes, &allocator));
    assert(queue.queued_frames == 0U && queue.queued_bytes == 0U && global_bytes == 0U);
    tracked_free(data);
    assert(live_allocations == 0U);
}

static void fatal_send_keeps_queue_for_cleanup(void)
{
    gateway_tx_queue_t queue;
    gateway_tx_queue_init(&queue);
    uint32_t global_bytes = 0U;
    assert(gateway_tx_queue_push(&queue, make_frame(29U, 0x50), 29U, &limits,
                                 &global_bytes, &allocator));
    fake_send_t fake;
    reset_fake(&fake);
    fake.fail = true;
    assert(gateway_tx_queue_drain(&queue, fake_send, &fake, &allocator, &global_bytes) ==
           GATEWAY_TX_DRAIN_ERROR);
    assert(queue.queued_frames == 1U && global_bytes == 29U && live_allocations == 2U);
    gateway_tx_queue_clear(&queue, &global_bytes, &allocator);
    assert(queue.queued_frames == 0U && queue.queued_bytes == 0U);
    assert(global_bytes == 0U && live_allocations == 0U);
}

static void global_limit_spans_clients(void)
{
    gateway_tx_queue_t first;
    gateway_tx_queue_t second;
    gateway_tx_queue_t third;
    gateway_tx_queue_init(&first);
    gateway_tx_queue_init(&second);
    gateway_tx_queue_init(&third);
    uint32_t global_bytes = 0U;
    for (uint32_t i = 0U; i < TEST_MAX_FRAMES; ++i) {
        assert(gateway_tx_queue_push(&first, make_frame(2048U, (uint8_t)i), 2048U, &limits,
                                     &global_bytes, &allocator));
        assert(gateway_tx_queue_push(&second, make_frame(2048U, (uint8_t)i), 2048U, &limits,
                                     &global_bytes, &allocator));
    }
    assert(global_bytes == TEST_GLOBAL_MAX_BYTES);
    uint8_t *extra = make_frame(29U, 0x60);
    assert(!gateway_tx_queue_push(&third, extra, 29U, &limits, &global_bytes, &allocator));
    tracked_free(extra);
    gateway_tx_queue_clear(&first, &global_bytes, &allocator);
    gateway_tx_queue_clear(&second, &global_bytes, &allocator);
    assert(global_bytes == 0U && live_allocations == 0U);
}

static void sustained_upload_pressure(void)
{
    gateway_tx_queue_t queue;
    gateway_tx_queue_init(&queue);
    uint32_t global_bytes = 0U;
    uint32_t sent_bytes = 0U;

    for (unsigned round = 0U; round < 200U; ++round) {
        for (uint32_t i = 0U; i < TEST_MAX_FRAMES; ++i) {
            assert(gateway_tx_queue_push(&queue, make_frame(2048U, (uint8_t)round), 2048U,
                                         &limits, &global_bytes, &allocator));
        }

        uint8_t *control = make_frame(29U, (uint8_t)(round ^ 0x80U));
        assert(!gateway_tx_queue_push(&queue, control, 29U, &limits, &global_bytes, &allocator));

        fake_send_t fake;
        reset_fake(&fake);
        fake.capture_output = false;
        fake.max_chunk = 257U;
        fake.budget = 4096U;
        assert(gateway_tx_queue_drain(&queue, fake_send, &fake, &allocator, &global_bytes) ==
               GATEWAY_TX_DRAIN_PENDING);
        sent_bytes += fake.output_length;

        fake.budget = UINT32_MAX;
        assert(gateway_tx_queue_drain(&queue, fake_send, &fake, &allocator, &global_bytes) ==
               GATEWAY_TX_DRAIN_EMPTY);
        sent_bytes += fake.output_length - 4096U;
        /* The rejected control buffer remains owned by the caller until the
         * queue has room for it again. */
        assert(global_bytes == 0U && live_allocations == 1U);

        assert(gateway_tx_queue_push(&queue, control, 29U, &limits, &global_bytes, &allocator));
        fake.output_length = 0U;
        fake.budget = UINT32_MAX;
        assert(gateway_tx_queue_drain(&queue, fake_send, &fake, &allocator, &global_bytes) ==
               GATEWAY_TX_DRAIN_EMPTY);
        sent_bytes += fake.output_length;
        assert(global_bytes == 0U && live_allocations == 0U);
    }

    assert(sent_bytes == 200U * (TEST_MAX_BYTES + 29U));
}

int main(void)
{
    queue_full_rejects_then_admits_control_frame();
    partial_send_preserves_offset_and_order();
    repeated_would_block_keeps_frame_until_recovery();
    allocation_failure_is_atomic();
    fatal_send_keeps_queue_for_cleanup();
    global_limit_spans_clients();
    sustained_upload_pressure();
    puts("VW553 TCP TX queue checks passed");
    return 0;
}
