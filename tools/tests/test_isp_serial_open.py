import importlib.util
from pathlib import Path
import unittest
from unittest.mock import patch, Mock, call

spec = importlib.util.spec_from_file_location('gd_isp_serial', Path(__file__).parents[1] / 'gd32_isp_flash.py')
isp = importlib.util.module_from_spec(spec)
spec.loader.exec_module(isp)

class SerialOpenTests(unittest.TestCase):
    def test_control_lines_are_inactive_before_port_open(self):
        events = []
        class Port:
            def __init__(self, **kwargs):
                self.port = kwargs['port']
                self.dtr = True
                self.rts = True
                self.opened = False
                self.baudrate = kwargs['baudrate']
                self.parity = kwargs['parity']
                self.timeout = kwargs['timeout']
                events.append(('constructed', self.port))
            def open(self):
                self.assert_state = (self.port, self.dtr, self.rts)
                events.append(('open', self.assert_state))
                self.opened = True
            def reset_input_buffer(self):
                assert self.opened
                events.append(('input_reset',))
            def reset_output_buffer(self):
                assert self.opened
                events.append(('output_reset',))
            def close(self):
                self.opened = False
        with patch.object(isp.serial, 'Serial', Port):
            link = isp._Link('/dev/test', 57600, 'E')
            self.assertEqual(events[:2], [('constructed', None), ('open', ('/dev/test', False, False))])
            self.assertEqual(link.ser.baudrate, 57600)
            link.close()

class AutoStartTests(unittest.TestCase):
    def test_already_running_gateway_does_not_issue_rom_go(self):
        link = Mock()
        with patch.object(isp, '_wait_at_ready', return_value=True), \
             patch.object(isp, 'RomIsp') as rom:
            isp._start_at_application(link, 0x08000000)
        rom.assert_not_called()

    def test_rom_handover_requires_at_startup_confirmation(self):
        link = Mock()
        with patch.object(isp, '_wait_at_ready', side_effect=[False, True]), \
             patch.object(isp, 'RomIsp') as rom:
            rom.return_value.sync.return_value = True
            isp._start_at_application(link, 0x08000000)
        rom.return_value.go.assert_called_once_with(0x08000000)
        self.assertEqual(link.reopen.call_args_list, [
            call(115200, isp.serial.PARITY_NONE),
            call(isp.ISP_BAUD, isp.serial.PARITY_EVEN),
            call(115200, isp.serial.PARITY_NONE)])

    def test_missing_rom_and_startup_is_an_error(self):
        with patch.object(isp, '_wait_at_ready', return_value=False), \
             patch.object(isp, 'RomIsp') as rom:
            rom.return_value.sync.return_value = False
            with self.assertRaises(isp.FlashError):
                isp._start_at_application(Mock(), 0x08000000)
        rom.return_value.go.assert_not_called()

    def test_go_ack_without_running_marker_is_an_error(self):
        with patch.object(isp, '_wait_at_ready', return_value=False), \
             patch.object(isp, 'RomIsp') as rom:
            rom.return_value.sync.return_value = True
            with self.assertRaisesRegex(isp.FlashError, 'startup marker is missing'):
                isp._start_at_application(Mock(), 0x08000000)

    def test_custom_rom_baud_is_used_for_go_handover(self):
        link = Mock()
        with patch.object(isp, '_wait_at_ready', side_effect=[False, True]), \
             patch.object(isp, 'RomIsp') as rom:
            rom.return_value.sync.return_value = True
            isp._start_at_application(link, 0x08000000, isp_baud=115200)
        self.assertEqual(link.reopen.call_args_list, [
            call(115200, isp.serial.PARITY_NONE),
            call(115200, isp.serial.PARITY_EVEN),
            call(115200, isp.serial.PARITY_NONE)])

    def test_fragmented_marker_and_timeout_restore(self):
        link = Mock()
        link.ser.timeout = 7
        link.ser.in_waiting = 16
        link.ser.read.side_effect = [b'noise\r\nVW553_', b'AT_RE', b'ADY\r\n']
        self.assertTrue(isp._wait_at_ready(link, 1))
        self.assertEqual(link.ser.timeout, 7)


if __name__ == '__main__':
    unittest.main()
