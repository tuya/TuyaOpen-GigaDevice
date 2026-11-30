#!/usr/bin/env python3
"""Emergency-only VW553 ROM ISP helper for Desk Buddy.

Normal automatic updates must use the VW553 BOOT-control interface plus an
H779 SPI AT+RST (or VW553 software reboot).  This helper is only for recovery
when the application cannot issue a software reset.

It requires an externally asserted BOOT0, uses an explicitly requested PH10
pulse as the emergency hardware reset, then discovers the ROM ISP data port by
probing every CH9114 interface at 115200 8E1.  No ttyACM*/ifXX value is assumed.
"""

from __future__ import annotations

import argparse
import glob
import importlib.util
import logging
import subprocess
import tempfile
from pathlib import Path

import serial

ROOT = Path(__file__).resolve().parents[3]
DEFAULT_IMAGE = ROOT / "boards/GD32H77X/GD32H77EI_DESK_BUDDY/firmware/vw553/vw553_desk_buddy_spi_v2.bin"
PYOCD = ROOT / ".venv/bin/pyocd"
PACK = ROOT / "platform/GD32H77X/gd32h77x_os/tools/packs/GigaDevice.GD32H77x_78x_DFP.0.6.1.pack"
ISP_BAUD = 115200
PH10_RESET_COMMANDS = """h
ww 0x58021c00 0xffdfffff
ww 0x58021c04 0xfffffbff
ww 0x58021c18 0x04000000
sleep 180
ww 0x58021c18 0x00000400
sleep 100
ww 0x58021c00 0xffffffff
g
"""


def load_isp_module():
    path = Path(__file__).with_name("gd32_isp_flash.py")
    spec = importlib.util.spec_from_file_location("gd32_isp_flash", path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load {path}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def ch9114_ports() -> list[str]:
    return sorted(glob.glob("/dev/serial/by-id/usb-wch.cn_USB_Quad_Serial_*-if*"))


def pulse_ph10_reset() -> None:
    if not PYOCD.is_file() or not PACK.is_file():
        raise RuntimeError(f"missing pyocd or DFP: {PYOCD}, {PACK}")
    with tempfile.NamedTemporaryFile("w", suffix=".cmd", delete=False) as command_file:
        command_file.write(PH10_RESET_COMMANDS)
        command_path = command_file.name
    try:
        result = subprocess.run(
            [str(PYOCD), "commander", "-t", "gd32h779iw", "--pack", str(PACK),
             "-x", command_path],
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=20,
            check=False,
        )
    finally:
        Path(command_path).unlink(missing_ok=True)
    if result.returncode != 0:
        raise RuntimeError(f"PH10 reset failed: {result.stdout.strip()}")


def is_rom_isp(port: str) -> bool:
    link = None
    try:
        link = serial.Serial(port=None, baudrate=ISP_BAUD, bytesize=8,
                             parity=serial.PARITY_EVEN, stopbits=1,
                             timeout=0.05, dsrdtr=False, rtscts=False)
        link.dtr = False
        link.rts = False
        link.port = port
        link.open()
        for _ in range(10):
            link.write(b"\x7f")
            link.flush()
            reply = link.read(1)
            if reply and reply[0] in (0x79, 0x1F):
                return True
    except serial.SerialException:
        return False
    finally:
        if link is not None:
            link.close()
    return False


def find_rom_isp_port() -> str:
    matches = [port for port in ch9114_ports() if is_rom_isp(port)]
    if len(matches) != 1:
        raise RuntimeError(
            "expected exactly one CH9114 ROM ISP data port, found: "
            f"{matches!r}; BOOT0/software-reset state is not ready"
        )
    return matches[0]


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", type=Path, default=DEFAULT_IMAGE)
    parser.add_argument("--baud", type=int, default=1000000)
    parser.add_argument("--isp-baud", type=int, default=ISP_BAUD)
    parser.add_argument(
        "--boot-high",
        action="store_true",
        help="confirm BOOT0 is externally held high; required",
    )
    parser.add_argument(
        "--emergency-ph10-reset",
        action="store_true",
        help="confirm an emergency PH10 hardware reset is authorized; required",
    )
    parser.add_argument("--verbose", action="store_true")
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    if not args.boot_high:
        raise SystemExit("refusing to flash: hold BOOT0 high and rerun with --boot-high")
    if not args.emergency_ph10_reset:
        raise SystemExit(
            "normal automatic updates use software reset; "
            "rerun with --emergency-ph10-reset only for authorized recovery"
        )
    if not args.image.is_file():
        raise RuntimeError(f"image not found: {args.image}")

    logging.basicConfig(
        level=logging.DEBUG if args.verbose else logging.INFO,
        format="%(asctime)s %(levelname)s %(message)s",
    )
    pulse_ph10_reset()
    port = find_rom_isp_port()
    print(f"ROM ISP data port discovered: {port}")
    isp = load_isp_module()
    result = isp.flash_firmware(
        device="GD32VW553",
        port=port,
        baud=args.baud,
        start="0x08000000",
        binfile=str(args.image),
        logger=logging.getLogger("vw553"),
        auto_start=False,
        isp_baud=args.isp_baud,
    )
    print(result)
    if not result.get("success"):
        return 1
    print("Release BOOT0 and software-reset VW553 to start the application.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
