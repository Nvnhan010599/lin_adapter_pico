/* net.h - the adapter over TCP: who may use it. Knows no chip and no network stack.
 *
 * Over USB:  WIFI, KEY and NET (net_command) set up the Wi-Fi and hand out the key.
 * Over TCP:  a connection is locked. Only a PC that proves to know the key gets through to the line protocol.
 * See docs/PROTOCOL.md, "Over Wi-Fi". */
#ifndef NET_H
#define NET_H

#include "proto.h"

#define NET_PORT        47902u           /* TCP; UDP: "LIN?" finds the adapter */
#define NET_SESSIONS    2u               /* one in use, one at the door */
#define NET_KEY         16u
#define NET_UNLOCK_US   5000000u         /* so long a connection may stay locked */
#define NET_SILENCE_US  5000000u         /* and so long an open one may say nothing */

typedef struct {                         /* kept in the flash */
    char    ssid[33];                    /* "": no Wi-Fi */
    char    pass[64];                    /* "": an open network */
    bool    has_key;
    uint8_t key[NET_KEY];
} net_settings_t;

typedef enum { NET_OFF, NET_JOINING, NET_UP, NET_BADPASS, NET_NOTFOUND, NET_FAILED } net_state_t;

typedef struct {
    void (*random)(uint8_t *to, size_t n);
    bool (*save)(const net_settings_t *s);
    void (*join)(const net_settings_t *s);               /* the Wi-Fi has changed; returns at once */
    net_state_t (*state)(char ip[16], int *rssi);        /* rssi in dBm */
} net_port_t;

typedef struct {
    bool     used, open, over;           /* open: unlocked. over: close it when its output is gone */
    uint64_t since;
    char     nonce[2u * 16u + 1u];
    char     line[PROTO_LINE + 1u];
    size_t   len;
    char     out[192];
    size_t   out_len, out_at;
} net_session_t;

typedef struct {
    const net_port_t *port;
    const char       *name;              /* LIN-1A2B */
    net_settings_t    set;
    proto_t           proto;             /* of the open session */
    net_session_t     s[NET_SESSIONS];
} net_t;

/* set: from the flash, or NULL */
void net_init(net_t *n, const net_port_t *port, const char *name, const net_settings_t *set, lin_t *lin,
              const char *model, const char *firmware, void (*lock)(void), void (*unlock)(void));

/* WIFI, KEY, NET for the proto_t of USB: proto.more = net_command, proto.more_ctx = the net_t */
bool net_command(proto_t *p, char **w, size_t words);

/* A connection came in -> its number, -1: refuse it. *replaced: this one is closed for it, or -1 */
int  net_accept(net_t *n, uint64_t now, int *replaced);
bool net_ready(const net_t *n, int i);                   /* another character may be fed */
void net_feed(net_t *n, int i, char c, uint64_t now);
void net_poll(net_t *n, uint64_t now);
const char *net_output(const net_t *n, int i, size_t *len);
void net_sent(net_t *n, int i, size_t len);
bool net_over(const net_t *n, int i);                    /* everything is said: close it, then net_closed */
void net_closed(net_t *n, int i);

/* the answer to a UDP packet, "" for none */
void net_found(const net_t *n, const char *packet, size_t len, char answer[96]);

#endif
