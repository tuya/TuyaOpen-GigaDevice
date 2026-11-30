#ifndef VW553_GATEWAY_SPI_PROTOCOL_H
#define VW553_GATEWAY_SPI_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VW553_SPI_FRAME_SIZE 256U
#define VW553_SPI_HEADER_SIZE 16U
#define VW553_SPI_PAYLOAD_SIZE 240U
#define VW553_SPI_FLAG_HELLO 0x01U
#define VW553_SPI_FLAG_HELLO_ACK 0x02U

typedef struct {
    uint16_t tx_next;
    uint16_t rx_expected;
    uint16_t pending_seq;
    uint16_t pending_len;
    uint8_t pending[VW553_SPI_PAYLOAD_SIZE];
    bool pending_valid;
    bool hello_received;
    bool established;
} vw553_spi_link_t;

typedef enum {
    VW553_SPI_RX_INVALID = -1,
    VW553_SPI_RX_CONTROL = 0,
    VW553_SPI_RX_ACCEPTED = 1,
    VW553_SPI_RX_DUPLICATE = 2,
    VW553_SPI_RX_RESYNC = 3,
} vw553_spi_rx_result_t;

uint16_t vw553_spi_crc16(const uint8_t *data, size_t len);
void vw553_spi_link_init(vw553_spi_link_t *link);
int vw553_spi_frame_encode(uint8_t frame[VW553_SPI_FRAME_SIZE], uint8_t flags,
                           uint16_t seq, uint16_t ack, const uint8_t *payload,
                           uint16_t len);
int vw553_spi_frame_decode(const uint8_t frame[VW553_SPI_FRAME_SIZE], uint8_t *flags,
                           uint16_t *seq, uint16_t *ack, const uint8_t **payload,
                           uint16_t *len);
int vw553_spi_link_prepare(vw553_spi_link_t *link, const uint8_t *stream,
                           size_t stream_len,
                           uint8_t frame[VW553_SPI_FRAME_SIZE]);
vw553_spi_rx_result_t vw553_spi_link_receive(vw553_spi_link_t *link,
                                              const uint8_t frame[VW553_SPI_FRAME_SIZE],
                                              bool accept_payload,
                                              const uint8_t **payload,
                                              uint16_t *len);

#endif
