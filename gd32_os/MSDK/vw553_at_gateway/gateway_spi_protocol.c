#include "gateway_spi_protocol.h"

#include <string.h>

#define VW553_SPI_MAGIC0 0xA7U
#define VW553_SPI_MAGIC1 0x5CU
#if defined(VW553_GATEWAY_SPI_CS_ONLY) && VW553_GATEWAY_SPI_CS_ONLY
#define VW553_SPI_VERSION 2U
#else
#define VW553_SPI_VERSION 1U
#endif

static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static void write_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

uint16_t vw553_spi_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFFU;
    size_t i;
    unsigned bit;

    for (i = 0; i < len; ++i) {
        crc ^= (uint16_t)data[i] << 8;
        for (bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x8000U) ? (uint16_t)((crc << 1) ^ 0x1021U)
                                  : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

void vw553_spi_link_init(vw553_spi_link_t *link)
{
    memset(link, 0, sizeof(*link));
}

int vw553_spi_frame_encode(uint8_t frame[VW553_SPI_FRAME_SIZE], uint8_t flags,
                           uint16_t seq, uint16_t ack, const uint8_t *payload,
                           uint16_t len)
{
    if (frame == NULL || len > VW553_SPI_PAYLOAD_SIZE ||
        (len != 0 && payload == NULL) ||
        (flags != 0 && flags != VW553_SPI_FLAG_HELLO && flags != VW553_SPI_FLAG_HELLO_ACK)) {
        return -1;
    }
    if (flags != 0 && len != 0) {
        return -1;
    }

    memset(frame, 0, VW553_SPI_FRAME_SIZE);
    frame[0] = VW553_SPI_MAGIC0;
    frame[1] = VW553_SPI_MAGIC1;
    frame[2] = VW553_SPI_VERSION;
    frame[3] = flags;
    write_le16(frame + 4, seq);
    write_le16(frame + 6, ack);
    write_le16(frame + 8, len);
    write_le16(frame + 10, 0);
    write_le16(frame + 12, vw553_spi_crc16(payload, len));
    write_le16(frame + 14, vw553_spi_crc16(frame, 14));
    if (len != 0) {
        memcpy(frame + VW553_SPI_HEADER_SIZE, payload, len);
    }
    return 0;
}

int vw553_spi_frame_decode(const uint8_t frame[VW553_SPI_FRAME_SIZE], uint8_t *flags,
                           uint16_t *seq, uint16_t *ack, const uint8_t **payload,
                           uint16_t *len)
{
    uint16_t frame_len;
    uint16_t i;

    if (frame == NULL || flags == NULL || seq == NULL || ack == NULL ||
        payload == NULL || len == NULL || frame[0] != VW553_SPI_MAGIC0 ||
        frame[1] != VW553_SPI_MAGIC1 || frame[2] != VW553_SPI_VERSION ||
        (frame[3] != 0 && frame[3] != VW553_SPI_FLAG_HELLO &&
         frame[3] != VW553_SPI_FLAG_HELLO_ACK) ||
        read_le16(frame + 10) != 0 ||
        read_le16(frame + 14) != vw553_spi_crc16(frame, 14)) {
        return -1;
    }

    frame_len = read_le16(frame + 8);
    if (frame_len > VW553_SPI_PAYLOAD_SIZE ||
        (frame[3] != 0 && frame_len != 0) ||
        read_le16(frame + 12) != vw553_spi_crc16(frame + VW553_SPI_HEADER_SIZE, frame_len)) {
        return -1;
    }
    for (i = (uint16_t)(VW553_SPI_HEADER_SIZE + frame_len); i < VW553_SPI_FRAME_SIZE; ++i) {
        if (frame[i] != 0) {
            return -1;
        }
    }

    *flags = frame[3];
    *seq = read_le16(frame + 4);
    *ack = read_le16(frame + 6);
    *payload = frame + VW553_SPI_HEADER_SIZE;
    *len = frame_len;
    return 0;
}

int vw553_spi_link_prepare(vw553_spi_link_t *link, const uint8_t *stream,
                           size_t stream_len,
                           uint8_t frame[VW553_SPI_FRAME_SIZE])
{
    uint16_t len;

    if (link == NULL || frame == NULL || (stream_len != 0 && stream == NULL)) {
        return -1;
    }
    if (!link->hello_received) {
        return vw553_spi_frame_encode(frame, VW553_SPI_FLAG_HELLO, 0, 0, NULL, 0);
    }
    if (!link->established) {
        return vw553_spi_frame_encode(frame, VW553_SPI_FLAG_HELLO_ACK, 0, 0, NULL, 0);
    }
    if (link->pending_valid) {
        return vw553_spi_frame_encode(frame, 0, link->pending_seq,
                                      link->rx_expected, link->pending,
                                      link->pending_len);
    }

    len = (uint16_t)(stream_len > VW553_SPI_PAYLOAD_SIZE ? VW553_SPI_PAYLOAD_SIZE : stream_len);
    if (len == 0) {
        return vw553_spi_frame_encode(frame, 0, link->tx_next,
                                      link->rx_expected, NULL, 0);
    }

    memcpy(link->pending, stream, len);
    link->pending_len = len;
    link->pending_seq = link->tx_next;
    link->pending_valid = true;
    return vw553_spi_frame_encode(frame, 0, link->pending_seq,
                                  link->rx_expected, link->pending, len);
}

vw553_spi_rx_result_t vw553_spi_link_receive(vw553_spi_link_t *link,
                                              const uint8_t frame[VW553_SPI_FRAME_SIZE],
                                              bool accept_payload,
                                              const uint8_t **payload,
                                              uint16_t *len)
{
    uint8_t flags;
    uint16_t seq, ack, frame_len;
    const uint8_t *frame_payload;
    bool was_established;

    if (link == NULL || payload == NULL || len == NULL ||
        vw553_spi_frame_decode(frame, &flags, &seq, &ack, &frame_payload, &frame_len) != 0) {
        return VW553_SPI_RX_INVALID;
    }

    *payload = NULL;
    *len = 0;
    if (flags == VW553_SPI_FLAG_HELLO) {
        was_established = link->established;
        if (was_established) {
            vw553_spi_link_init(link);
            link->hello_received = true;
            return VW553_SPI_RX_RESYNC;
        }
        if (!link->hello_received) {
            link->hello_received = true;
        }
        return VW553_SPI_RX_CONTROL;
    }

    if (flags == VW553_SPI_FLAG_HELLO_ACK) {
        if (!link->established) {
            link->hello_received = true;
            link->established = true;
        }
        return VW553_SPI_RX_CONTROL;
    }

    if (!link->hello_received) {
        return VW553_SPI_RX_CONTROL;
    }

    /* HELLO exchange is pipelined: the first regular frame proves the peer
     * observed our HELLO and drains any already-clocked HELLO snapshot. */
    link->established = true;

    if (link->pending_valid && ack == (uint16_t)(link->pending_seq + 1U)) {
        link->tx_next = ack;
        link->pending_valid = false;
        link->pending_len = 0;
    }

    if (frame_len == 0) {
        return VW553_SPI_RX_CONTROL;
    }
    if (seq == link->rx_expected) {
        if (!accept_payload) {
            return VW553_SPI_RX_CONTROL;
        }
        link->rx_expected++;
        *payload = frame_payload;
        *len = frame_len;
        return VW553_SPI_RX_ACCEPTED;
    }
    if (seq == (uint16_t)(link->rx_expected - 1U)) {
        return VW553_SPI_RX_DUPLICATE;
    }
    return VW553_SPI_RX_CONTROL;
}
