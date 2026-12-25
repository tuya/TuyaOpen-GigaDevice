"""Compile the gateway parser and power command with mock Wi-Fi and AT I/O."""

from pathlib import Path
import subprocess
import tempfile
import unittest

AT = Path(__file__).resolve().parents[1] / "atcmd"


def section(name, start, end):
    source = (AT / name).read_text(encoding="utf-8")
    pos = source.index(start)
    return source[pos:source.index(end, pos)]


MOCK = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define DEBUG_ASSERT assert
#define sys_zalloc(n) calloc(1,n)
#define sys_mfree free
#define co_snprintf snprintf
#define AT_TRACE(...)
#define WIFI_VIF_INDEX_DEFAULT 0
#define WIFI_STA_PS_MODE_OFF 0
#define WIFI_STA_PS_MODE_BASED_ON_TD 2
static char reply[128];
static unsigned mode, interval, calls, fail_at;
static void at_hw_send(char *data, int size) {
    assert(size > 0 && size < (int)sizeof(reply));
    memcpy(reply, data, size);
    reply[size] = 0;
}
static int wifi_netlink_ps_mode_set(int vif, uint8_t value) {
    assert(vif == 0);
    if (++calls == fail_at) return -1;
    mode = value;
    return 0;
}
static int wifi_netlink_listen_interval_set(uint8_t value) {
    if (++calls == fail_at) return -1;
    interval = value;
    return 0;
}
"""

CHECK = r"""
static void check(const char *input, const char *expected) {
    char cmd[64], *args[AT_MAX_ARGC];
    strcpy(cmd, input);
    reply[0] = 0;
    int argc = atcmd_parse(cmd, args);
    at_tuya_ps(argc, args);
    assert(strcmp(reply, expected) == 0);
}
int main(void) {
    check("AT+TY553XPS=0,0", "OK\r\n");
    check("AT+TY553XPS?", "+TY553XPS:0,0\r\nOK\r\n");
    assert(calls == 2 && !mode && !interval);
    for (unsigned i = 1; i <= 10; ++i) {
        char cmd[32], expected[48];
        snprintf(cmd, sizeof(cmd), "AT+TY553XPS=2,%u", i);
        snprintf(expected, sizeof(expected), "+TY553XPS:2,%u\r\nOK\r\n", i);
        check(cmd, "OK\r\n");
        check("AT+TY553XPS?", expected);
        assert(mode == 2 && interval == i);
    }
    const char *invalid[] = {"", "=2", "=1,1", "=2,0", "=0,3", "=2,11", "=2,-1",
                             "=2,1x", "=2,01", "=2,1,2", "?=2,3"};
    unsigned before = calls;
    for (unsigned i = 0; i < sizeof(invalid)/sizeof(*invalid); ++i) {
        char cmd[32] = "AT+TY553XPS";
        check(strcat(cmd, invalid[i]), "ERROR\r\n");
    }
    assert(calls == before);
    check("AT+TY553XPS?", "+TY553XPS:2,10\r\nOK\r\n");
    for (unsigned i = 1; i <= 2; ++i) {
        fail_at = calls + i;
        check("AT+TY553XPS=2,3", "ERROR\r\n");
        check("AT+TY553XPS?", "+TY553XPS:0,0\r\nOK\r\n");
        assert(!mode && !interval);
        check("AT+TY553XPS=2,3", "OK\r\n");
    }
    check("AT+TY553XPS=0,0", "OK\r\n");
    assert(!mode && !interval);
}
"""


class WifiPowerTest(unittest.TestCase):
    def test_gateway(self):
        self.assertIn('{"AT+TY553XPS", at_tuya_ps}', (AT / "atcmd.c").read_text(encoding="utf-8"))
        code = "\n".join([
            MOCK,
            section("atcmd.h", "#define AT_RSP_START", "#define AT_RSP_FAIL"),
            section("atcmd.h", "#define AT_MAX_ARGC", "#define AT_COLON"),
            section("atcmd.c", "static char *get_next_param(", "static void atcmd_task("),
            section("atcmd_wifi.c", "static void at_tuya_ps(", "void at_cw_ap_cur_join("),
            CHECK,
        ])
        with tempfile.TemporaryDirectory() as tmp:
            test = Path(tmp) / "wifi_power"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Werror", "-x", "c", "-", "-o", test],
                           input=code, text=True, check=True)
            subprocess.run([test], check=True)


if __name__ == "__main__":
    unittest.main()
