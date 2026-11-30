#ifndef VW553_GATEWAY_SPI_TRANSPORT_H
#define VW553_GATEWAY_SPI_TRANSPORT_H

#include <stddef.h>
#include <stdint.h>

#define GW_SPI_WAIT_MS 1000U

typedef int (*gateway_spi_rx_can_accept_fn)(size_t len);
typedef void (*gateway_spi_rx_fn)(const uint8_t *data, size_t len);
typedef void (*gateway_spi_reset_fn)(void);

int gateway_spi_transport_init(gateway_spi_rx_can_accept_fn can_accept,
                               gateway_spi_rx_fn receive,
                               gateway_spi_reset_fn reset);
void gateway_spi_transport_deinit(void);
int gateway_spi_transport_write(const uint8_t *data, size_t len);
int gateway_spi_transport_arm_rx(uint8_t *data, size_t len);
int gateway_spi_transport_wait_rx(uint32_t timeout_ms);
int gateway_spi_transport_wait_idle(uint32_t timeout_ms);

#endif
