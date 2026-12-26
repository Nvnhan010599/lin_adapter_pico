/* wifi.h - joins the Wi-Fi and carries the characters of net.h over TCP. Core 0 only */
#ifndef WIFI_H
#define WIFI_H

#include "net.h"

extern net_t Net;

/* after cyw43_arch_init */
void wifi_init(lin_t *lin, const char *model, const char *firmware, void (*lock)(void), void (*unlock)(void));
void wifi_poll(void);                            /* call it all the time */

#endif
