#include "lwip/opt.h"
#if !defined(CONFIG_ATCMD) || !LWIP_TCP_KEEPALIVE
#error "VW553 gateway and lwIP must share app_cfg.h with TCP keepalive enabled"
#endif
/* This TU is deliberately compiled inside the lwIP target. */
