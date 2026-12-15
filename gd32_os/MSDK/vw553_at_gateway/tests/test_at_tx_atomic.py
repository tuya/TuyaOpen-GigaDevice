#!/usr/bin/env python3
"""Regression checks for VW553 AT UART frame atomicity.

The gateway sends command responses, TCP/UDP +IPD data, and BLE URCs from
different tasks.  Every complete frame must be emitted while holding the AT TX
lock; binary payload markers must remain opaque until the declared frame length
has been consumed.
"""

from __future__ import annotations

import re
import threading
import time
import unittest
from pathlib import Path


APP_ROOT = Path(__file__).resolve().parents[1]
ATCMD_C = APP_ROOT / "atcmd" / "atcmd.c"
ATCMD_H = APP_ROOT / "atcmd" / "atcmd.h"
ATCMD_TCPIP_C = APP_ROOT / "atcmd" / "atcmd_tcpip.c"
ATCMD_TCPIP_H = APP_ROOT / "atcmd" / "atcmd_tcpip.h"
ATCMD_BLE_C = APP_ROOT / "ble" / "atcmd_ble.c"
DATATRANS_C = APP_ROOT / "ble" / "ble_datatrans_srv.c"


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8")


def function_body(source: str, signature: str) -> str:
    """Return a C function body using brace matching, without a C parser."""
    search_from = 0
    while True:
        start = source.index(signature, search_from)
        brace = source.find("{", start + len(signature))
        semicolon = source.find(";", start + len(signature))
        if brace != -1 and (semicolon == -1 or brace < semicolon):
            break
        search_from = start + len(signature)

    depth = 0
    for index in range(brace, len(source)):
        char = source[index]
        if char == "{":
            depth += 1
        elif char == "}":
            depth -= 1
            if depth == 0:
                return source[brace + 1 : index]
    raise AssertionError(f"unterminated function: {signature}")


def ipd_frame(fd: int, payload: bytes) -> bytes:
    return (
        f"+IPD,{fd},{len(payload)}: ".encode("ascii")
        + payload
        + b"\r\nOK\r\n"
    )


def parse_ipd_frame(stream: bytes) -> tuple[int, bytes, bytes]:
    match = re.match(rb"\+IPD,(\d+),(\d+): ", stream)
    if match is None:
        raise AssertionError(f"missing IPD header: {stream[:64]!r}")

    fd = int(match.group(1))
    payload_len = int(match.group(2))
    payload_start = match.end()
    payload_end = payload_start + payload_len
    trailer_end = payload_end + len(b"\r\nOK\r\n")
    if stream[payload_end:trailer_end] != b"\r\nOK\r\n":
        raise AssertionError("IPD trailer is not intact")
    return fd, stream[payload_start:payload_end], stream[trailer_end:]


class AtomicUartModel:
    """One-lock, complete-frame model of at_hw_send_frame()."""

    def __init__(self) -> None:
        self.output = bytearray()
        self.lock = threading.Lock()

    def send_frame(self, fragments: tuple[bytes, ...]) -> None:
        with self.lock:
            for fragment in fragments:
                self.output.extend(fragment)


class AtTxAtomicSourceTest(unittest.TestCase):
    def test_only_one_raw_at_uart_write_path(self) -> None:
        raw_write_files: list[str] = []
        for path in APP_ROOT.rglob("*.c"):
            source = read(path)
            if "uart_putc_noint(at_uart_conf.usart_periph" in source:
                raw_write_files.append(path.relative_to(APP_ROOT).as_posix())

        self.assertEqual(raw_write_files, ["atcmd/atcmd.c"])

        atcmd_c = read(ATCMD_C)
        raw_body = function_body(atcmd_c, "static void at_uart_send_raw(")
        self.assertIn("uart_putc_noint(at_uart_conf.usart_periph", raw_body)
        self.assertNotIn("sys_sema_down", raw_body)
        self.assertNotIn("sys_sema_up", raw_body)

    def test_frame_helper_owns_lock_and_has_no_response_wait(self) -> None:
        body = function_body(read(ATCMD_C), "void at_hw_send_frame(")
        self.assertIn("sys_sema_down(&at_hw_tx_sema, 0);", body)
        self.assertIn("sys_sema_up(&at_hw_tx_sema);", body)
        self.assertIn("at_uart_send_raw", body)
        self.assertEqual(body.count("sys_sema_down(&at_hw_tx_sema, 0);"), 1)
        self.assertEqual(body.count("sys_sema_up(&at_hw_tx_sema);"), 1)
        self.assertNotIn("at_hw_dma_sema", body)
        self.assertNotIn("SEND OK", body)
        self.assertNotIn("at_hw_dma_receive_with_prompt", body)

    def test_single_fragment_wrapper_uses_atomic_helper(self) -> None:
        body = function_body(read(ATCMD_C), "void at_hw_send(")
        self.assertIn("at_hw_send_frame(&fragment, 1);", body)
        self.assertNotIn("uart_putc_noint", body)

    def test_ipd_uses_one_atomic_frame(self) -> None:
        tcpip = read(ATCMD_TCPIP_C)
        helper = function_body(tcpip, "static void cip_send_ipd_atomic(")
        self.assertIn("at_hw_send_frame(fragments", helper)
        self.assertIn('"+IPD', tcpip)
        self.assertEqual(tcpip.count("cip_send_ipd_atomic(ipd_header"), 2)
        self.assertNotIn("sys_memcpy(rsp_buf + rsp_buf_idx, rx_buf, recv_sz)", tcpip)

    def test_all_output_macros_use_shared_helper(self) -> None:
        header = read(ATCMD_H)
        self.assertIn("void at_hw_send_frame(", header)
        self.assertIn("at_hw_send(buf, len)", header)
        self.assertGreaterEqual(
            header.count("at_hw_send(rsp_buf, rsp_buf_idx);"), 3
        )

    def test_ble_payload_and_urc_paths_use_shared_helper(self) -> None:
        ble = read(ATCMD_BLE_C)
        callback = function_body(ble, "void at_ble_passth_rx_callback(")
        self.assertIn("AT_RSP_DIRECT", callback)
        self.assertIn('"+TY553XBLE:CONN', ble)
        self.assertIn('"+TY553XBLE:DISC', ble)

        datatrans = read(DATATRANS_C)
        self.assertIn("at_hw_send(enabled", datatrans)
        self.assertIn("at_hw_send(disabled", datatrans)

    def test_cip_recvdata_never_blocks_shared_rx_task(self) -> None:
        body = function_body(read(ATCMD_TCPIP_C), "void at_cip_recvdata(")
        self.assertIn("recv(fd, recv_data, recv_len, MSG_DONTWAIT)", body)

    def test_cipsend_queues_payload_without_local_socket_handoff(self) -> None:
        source = read(ATCMD_TCPIP_C)
        send_body = function_body(source, "static int at_tcp_send(")
        enqueue_body = function_body(source, "static bool cip_tx_enqueue(")
        drain_body = function_body(source, "static bool cip_tx_drain_client(")

        self.assertIn("cip_tx_commit(idx, (uint8_t *)tx_buf, tx_len)", send_body)
        self.assertIn("send_data.send_data_addr = 0U;", send_body)
        self.assertIn("send_data.send_data_len = 0U;", send_body)
        self.assertIn('AT_RSP("SEND OK', send_body)
        self.assertIn('AT_RSP("SEND BUSY', send_body)
        self.assertIn("sys_mutex_get(&cip_tx_queue_lock);", enqueue_body)
        self.assertIn("sys_mutex_put(&cip_tx_queue_lock);", enqueue_body)
        self.assertIn("sys_mutex_get(&cip_tx_queue_lock);", drain_body)
        self.assertIn("sys_mutex_put(&cip_tx_queue_lock);", drain_body)
        self.assertIn("CIP_TX_STALL_TIMEOUT_MS", source)
        self.assertIn("TXQ_STALL", drain_body)
        self.assertIn("cip_info_cli_free_reason(index, \"TX_ERROR\")", drain_body)

    def test_cipsend_reserves_queue_before_prompt(self) -> None:
        source = read(ATCMD_TCPIP_C)
        send_body = function_body(source, "static int at_tcp_send(")
        reserve_body = function_body(source, "static bool cip_tx_reserve(")
        commit_body = function_body(source, "static bool cip_tx_commit(")

        self.assertIn("cip_tx_reserve(idx, tx_len)", send_body)
        self.assertIn("cip_tx_commit(idx, (uint8_t *)tx_buf, tx_len)", send_body)
        self.assertIn("SEND BUSY", send_body)
        self.assertLess(send_body.index("cip_tx_reserve(idx, tx_len)"),
                        send_body.index("at_hw_dma_receive_with_prompt"))
        self.assertIn("cip_tx_reserved_index", reserve_body)
        self.assertIn("cip_tx_reserved_bytes", commit_body)
        self.assertIn("cip_tx_reservation_cancel", source)

    def test_tcp_send_and_recv_are_serialized_per_socket(self) -> None:
        source = read(ATCMD_TCPIP_C)
        header = read(ATCMD_TCPIP_H)
        init_body = function_body(source, "void cip_info_init(")
        free_body = function_body(source, "static void cip_info_cli_free(")
        send_body = function_body(
            source, "static gateway_tx_send_result_t cip_tx_send("
        )
        recv_body = function_body(source, "void at_cip_recvdata(")

        self.assertIn("os_mutex_t  socket_lock;", header)
        self.assertIn("sys_mutex_init(&cip_info.cli[i].socket_lock);", init_body)
        self.assertIn("os_mutex_t socket_lock = cip_info.cli[index].socket_lock;", free_body)
        self.assertIn("cip_info.cli[index].socket_lock = socket_lock;", free_body)
        self.assertNotIn("sys_mutex_free(&cip_info.cli[index].socket_lock);", free_body)
        self.assertIn("sys_mutex_try_get(&cip_info.cli[index].socket_lock, 0)", send_body)
        self.assertIn("sys_mutex_put(&cip_info.cli[index].socket_lock);", send_body)
        self.assertIn("send_errno == ENOBUFS", send_body)
        self.assertIn("send_errno == EINTR", send_body)
        self.assertIn("sys_mutex_get(&cip_info.cli[idx].socket_lock);", recv_body)
        self.assertIn("sys_mutex_put(&cip_info.cli[idx].socket_lock);", recv_body)
        self.assertIn("(errno == ENOBUFS)", recv_body)
        self.assertIn("(errno == EINTR)", recv_body)
        self.assertLess(
            recv_body.index("sys_mutex_get(&cip_info.cli[idx].socket_lock);"),
            recv_body.index("recv(fd, recv_data, recv_len, MSG_DONTWAIT)"),
        )
        self.assertLess(
            recv_body.index("recv(fd, recv_data, recv_len, MSG_DONTWAIT)"),
            recv_body.index("sys_mutex_put(&cip_info.cli[idx].socket_lock);"),
        )


class IpdFramingTest(unittest.TestCase):
    def test_binary_markers_inside_payload_are_opaque(self) -> None:
        payload = (
            b"certificate-prefix\r\nOK\r\nERROR\r\nAT+CIPSEND=0,67\r\n"
            b"SEND OK\r\n>\r\n\x00\xffTLS-record"
        )
        frame = ipd_frame(5, payload)
        fd, decoded, remainder = parse_ipd_frame(frame)

        self.assertEqual(fd, 5)
        self.assertEqual(decoded, payload)
        self.assertEqual(remainder, b"")

    def test_concurrent_frames_never_interleave(self) -> None:
        uart = AtomicUartModel()
        payloads = [
            f"frame-{index}:OK\r\nERROR\r\nAT+CIPSEND\r\n".encode("ascii")
            + bytes([index, 0, 0xFF])
            for index in range(16)
        ]

        def emit(index: int, payload: bytes) -> None:
            # Vary scheduling while keeping each frame one lock scope.
            time.sleep((index % 4) * 0.0005)
            uart.send_frame((ipd_frame(index % 3, payload),))

        threads = [
            threading.Thread(target=emit, args=(index, payload))
            for index, payload in enumerate(payloads)
        ]
        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join()

        stream = bytes(uart.output)
        decoded_payloads: list[bytes] = []
        for _ in payloads:
            _, payload, stream = parse_ipd_frame(stream)
            decoded_payloads.append(payload)
        self.assertEqual(stream, b"")
        self.assertCountEqual(decoded_payloads, payloads)


if __name__ == "__main__":
    unittest.main(verbosity=2)
