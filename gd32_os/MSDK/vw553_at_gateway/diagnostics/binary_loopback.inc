/* Test-only command. Enable with VW553_GATEWAY_DIAGNOSTICS=ON. */
static uint32_t loop_crc32(const uint8_t *data, size_t size)
{
    uint32_t crc = 0xffffffffU;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
    }
    return ~crc;
}

static void at_binary_loopback(int argc, char **argv)
{
    char *end;
    unsigned long size, sequence, receive_timeout = 10000;
    uint8_t *data;
    char header[96];
    int header_len;
    if ((argc != 3 && argc != 4) || argv[1][0] < '0' || argv[1][0] > '9' ||
        argv[2][0] < '0' || argv[2][0] > '9') goto error;
    size = strtoul(argv[1], &end, 10);
    if (*end || size < 1 || size > 4096) goto error;
    sequence = strtoul(argv[2], &end, 10);
    if (*end || sequence > 65535) goto error;
    if (argc == 4) {
        if (argv[3][0] < '0' || argv[3][0] > '9') goto error;
        receive_timeout = strtoul(argv[3], &end, 10);
        if (*end || receive_timeout < 1000 || receive_timeout > 120000) goto error;
    }
    data = sys_malloc(size);
    if (!data) goto error;
    /* Arm binary capture before publishing the prompt. */
    if (gateway_spi_transport_arm_rx(data, size) != 0) {
        sys_mfree(data);
        goto error;
    }
    at_hw_send(">", 1);
    if (gateway_spi_transport_wait_rx((uint32_t)receive_timeout) != 0) {
        sys_mfree(data);
        goto error;
    }
    header_len = snprintf(header, sizeof(header), "+TY553XLOOP:%lu,%lu,%08lx\r\n",
                          sequence, size, (unsigned long)loop_crc32(data, size));
    if (header_len <= 0 || header_len >= (int)sizeof(header)) {
        sys_mfree(data);
        goto error;
    }
    {
        const at_hw_send_fragment_t frame[] = {
            {header, (uint32_t)header_len}, {(const char *)data, (uint32_t)size},
            {"\r\nOK\r\n", 6},
        };
        at_hw_send_frame(frame, 3);
    }
    sys_mfree(data);
    return;
error:
    at_hw_send("ERROR\r\n", 7);
}
