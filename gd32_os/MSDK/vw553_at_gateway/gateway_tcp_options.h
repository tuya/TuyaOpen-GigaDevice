#ifndef GATEWAY_TCP_OPTIONS_H
#define GATEWAY_TCP_OPTIONS_H
typedef struct {
    int nodelay;
    int alive;
    int idle;
    int interval;
    int count;
} gateway_tcp_options_t;
int gateway_tcp_options_get(int fd, gateway_tcp_options_t *options);
int gateway_tcp_options_set(int fd, const gateway_tcp_options_t *options);
typedef int (*gateway_tcp_printf_t)(char *, int, const char *, ...);
int gateway_tcp_options_format(gateway_tcp_printf_t print, char *buffer, int capacity,
                               int id, unsigned generation, const gateway_tcp_options_t *options);
#endif
