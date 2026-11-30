# VW553 SPI byte-stream transport

The optional `VW553_GATEWAY_SPI` backend transports the existing AT byte stream
without enabling the vendor `CONFIG_ATCMD_SPI` mode. AT commands, responses,
URCs, and binary `+IPD` payloads keep their current logical bytes. SPI packet
boundaries are removed before bytes enter the AT command parser and are added
only around bytes leaving it.

## Frame

The host is SPI master; the VW553 is slave. SPI uses Mode 0, MSB-first, and
8-bit words. Every transaction clocks exactly 256 bytes. Header fields are
little-endian where multibyte:

| Offset | Size | Field |
|---:|---:|---|
| 0 | 2 | Magic `A7 5C` |
| 2 | 1 | Version `1` |
| 3 | 1 | Flags: `0` data/poll, `1` HELLO, `2` HELLO_ACK; other values invalid |
| 4 | 2 | Sequence number |
| 6 | 2 | Cumulative ACK: next expected sequence |
| 8 | 2 | Payload length, `0..240` |
| 10 | 2 | Reserved, must be zero |
| 12 | 2 | Payload CRC16 |
| 14 | 2 | Header CRC16 over bytes `0..13` |
| 16 | 0..240 | Payload bytes |
| 16+length | remaining | Zero padding |

CRC is CRC-16/CCITT-FALSE (init `FFFF`, poly `1021`, no reflection, xorout
`0000`). The payload CRC covers only the declared payload; an empty payload has
CRC `FFFF`. The header CRC includes the payload CRC but excludes itself and
padding.

## Reliability and handshake

Each direction has an independent 16-bit stop-and-wait sequence. Only
non-empty data frames consume sequence numbers. A sender holds its current
payload and retransmits it with the same sequence until the peer ACK becomes
`seq + 1`; counters wrap naturally. A receiver delivers `rx_expected` once and
increments it. A duplicate (`rx_expected - 1`) is not delivered again. A frame
rejected because the AT ingress queue is full does not advance `rx_expected`,
but its ACK field is still processed so opposite-direction traffic can drain.
Empty polls and control frames do not consume sequence numbers.

Startup states are START → HANDSHAKE_ACK → ESTABLISHED. START sends HELLO and
ignores normal data until the peer is known. A legal HELLO moves the receiver
to HANDSHAKE_ACK, where it sends HELLO_ACK. A HELLO_ACK in START proves the
peer received this side's HELLO and establishes the link; in HANDSHAKE_ACK,
either HELLO_ACK or a normal frame establishes it. Repeated HELLO while
handshaking is a delayed full-duplex snapshot and does not repeatedly reset the
link. HELLO received after establishment means the peer restarted: clear
pending transport/AT stream state, reset sequence counters, and handshake
again. Do not replay the abandoned AT bytes.

## GPIO transaction

H779 drives REQUEST/soft NSS high. VW553 prepares both DMA directions, then
raises READY. H779 waits for READY and clocks all 256 bytes. H779 lowers
REQUEST only after the complete clock burst; VW553 waits for both DMA
completions and REQUEST low before validating or accepting MOSI and lowering
READY. Waits are bounded. Invalid or short transfers are not delivered; the
SPI peripheral/FIFO is flushed/reset before the next DMA arm. Short-frame
recovery still needs logic-analyzer and real-board verification.

| Function | H779V-START | GD32VW553 |
|---|---|---|
| SCK | PE2 AF5 | PA2 AF5 |
| MISO | PE5 AF5 | PA1 AF5 |
| MOSI | PE6 AF5 | PA0 AF5 |
| REQUEST / software NSS | PE4 GPIO | PA3 input |
| READY | PE3 GPIO/EXTI | PA4 output |

On the LCKFB VW553 board PA0 is also a key and PA1 an LED. Isolate or otherwise
resolve those board loads before wiring. UART remains the default build.

The pure codec and stop-and-wait state implementation live in
`gateway_spi_protocol.c`; the GPIO/DMA transport is in
`gateway_spi_transport.c`. Both use the same frame definition as H779's
`at_spi_protocol.c`.
