#include "gateway_tcp_options.h"
#ifdef GATEWAY_TCP_OPTIONS_HOST_TEST
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#else
#include "lwip/sockets.h"
#endif
#include <limits.h>

int gateway_tcp_options_format(gateway_tcp_printf_t print, char *buffer, int capacity,
                               int id, unsigned generation, const gateway_tcp_options_t *options)
{
    if (!print || !buffer || capacity <= 0 || !options) return -1;
    /* co_snprintf supports %u, but not the standard-C length modifier %lu. */
    int length = print(buffer, capacity, "+CIPTCPOPT:%d,%u,%d,%d,%d,%d,%d\r\n",
                       id, generation, options->nodelay, options->alive,
                       options->idle, options->interval, options->count);
    return length < 0 || length >= capacity ? -1 : length;
}

static int get_option(int fd, int level, int name, int *value)
{
    socklen_t size = sizeof(*value);
    return getsockopt(fd, level, name, value, &size);
}

int gateway_tcp_options_get(int fd, gateway_tcp_options_t *options)
{
    int type;
    if (!options || get_option(fd, SOL_SOCKET, SO_TYPE, &type) || type != SOCK_STREAM) return -1;
    int failed = get_option(fd, IPPROTO_TCP, TCP_NODELAY, &options->nodelay) ||
           get_option(fd, SOL_SOCKET, SO_KEEPALIVE, &options->alive) ||
           get_option(fd, IPPROTO_TCP, TCP_KEEPIDLE, &options->idle) ||
           get_option(fd, IPPROTO_TCP, TCP_KEEPINTVL, &options->interval) ||
           get_option(fd, IPPROTO_TCP, TCP_KEEPCNT, &options->count) ? -1 : 0;
    if (failed) return -1;
    /* lwIP returns option flag masks; POSIX permits any nonzero true value. */
    options->nodelay = options->nodelay != 0;
    options->alive = options->alive != 0;
    return 0;
}

static int apply(int fd, const gateway_tcp_options_t *options)
{
    return setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &options->nodelay, sizeof(int)) ||
           setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &options->idle, sizeof(int)) ||
           setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &options->interval, sizeof(int)) ||
           setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &options->count, sizeof(int)) ||
           setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &options->alive, sizeof(int)) ? -1 : 0;
}

int gateway_tcp_options_set(int fd, const gateway_tcp_options_t *options)
{
    gateway_tcp_options_t old, actual;
    if (!options || (options->nodelay != 0 && options->nodelay != 1) ||
        (options->alive != 0 && options->alive != 1) || options->idle < 1 ||
        options->interval < 1 || options->count < 1 || options->idle > INT_MAX / 1000 ||
        options->interval > INT_MAX / 1000 || options->count > 127 ||
        gateway_tcp_options_get(fd, &old)) return -1;
    if (apply(fd, options) || gateway_tcp_options_get(fd, &actual) ||
        actual.nodelay != options->nodelay || actual.alive != options->alive ||
        actual.idle != options->idle || actual.interval != options->interval ||
        actual.count != options->count) {
        (void)apply(fd, &old);
        return -1;
    }
    return 0;
}
