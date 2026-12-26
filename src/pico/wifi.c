/* wifi.c - see wifi.h. lwIP runs inside cyw43_arch_poll, so its callbacks never come in between */
#include "wifi.h"
#include "store.h"

#include "lwip/dhcp.h"
#include "lwip/tcp.h"
#include "lwip/udp.h"
#include "pico/cyw43_arch.h"
#include "pico/rand.h"
#include "pico/stdlib.h"
#include "pico/unique_id.h"
#include <stdio.h>
#include <string.h>

#define LOOK_US     100000u
#define JOIN_US     20000000u            /* so long an attempt may take */
#define LOST_US     8000000u             /* a lost connection may come back by itself */
#define AGAIN_US    3000000u             /* and so long until the next one */

typedef struct {
    struct tcp_pcb *pcb;
    struct pbuf    *in;                  /* received, not read yet */
    size_t          at;                  /* in the first pbuf */
    bool            used, gone;
} conn_t;

net_t Net;
static char            Name[16];
static conn_t          Conn[NET_SESSIONS];
static struct tcp_pcb *Door;
static struct udp_pcb *Finder;

/* ------------------------------ joining ------------------------------ */
static struct {
    net_state_t state;
    bool        trying, up;
    bool        wpa3;                    /* the attempts take turns: WPA/WPA2, WPA2/WPA3 */
    uint64_t    look, until, again;
} Wifi;

static void join(const net_settings_t *s)
{
    if (Wifi.trying || Wifi.up) {
        (void)cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
    }
    memset(&Wifi, 0, sizeof(Wifi));
    Wifi.state = (s->ssid[0] == '\0') ? NET_OFF : NET_JOINING;
}

static void attempt(uint64_t now)
{
    const char *pass = (Net.set.pass[0] == '\0') ? NULL : Net.set.pass;
    cyw43_arch_enable_sta_mode();
    netif_set_hostname(&cyw43_state.netif[CYW43_ITF_STA], Name);
    int r = cyw43_arch_wifi_connect_async(Net.set.ssid, pass, Wifi.wpa3 ? CYW43_AUTH_WPA3_WPA2_AES_PSK : CYW43_AUTH_WPA2_MIXED_PSK);
    Wifi.wpa3   = !Wifi.wpa3;
    Wifi.trying = (r == 0);
    Wifi.until  = now + JOIN_US;
    Wifi.again  = now + AGAIN_US;
}

static void failed(net_state_t why, uint64_t now)
{
    (void)cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);
    Wifi.state  = why;
    Wifi.trying = false;
    Wifi.up     = false;
    Wifi.again  = now + AGAIN_US;
}

static void join_poll(uint64_t now)
{
    if ((Net.set.ssid[0] == '\0') || (now < Wifi.look)) {
        return;
    }
    Wifi.look = now + LOOK_US;
    if (!Wifi.trying && !Wifi.up) {
        if (now >= Wifi.again) {
            attempt(now);
        }
        return;
    }
    int link = cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA);
    if (link == CYW43_LINK_UP) {
        if (!Wifi.up) {
            /* saving power would cost up to 200 ms for each answer */
            (void)cyw43_wifi_pm(&cyw43_state, cyw43_pm_value(CYW43_NO_POWERSAVE_MODE, 20, 1, 1, 1));
        }
        Wifi.up     = true;
        Wifi.trying = false;
        Wifi.state  = NET_UP;
        Wifi.until  = now + LOST_US;
    } else if (link == CYW43_LINK_BADAUTH) {
        failed(NET_BADPASS, now);
    } else if (link == CYW43_LINK_NONET) {
        failed(NET_NOTFOUND, now);
    } else if ((link < 0) || (now >= Wifi.until)) {
        failed(NET_FAILED, now);
    } else if (Wifi.up) {
        Wifi.state = NET_JOINING;        /* lost; it may come back by itself until Wifi.until */
    } else {
        /* the attempt goes on; what the last one has found out stays visible */
    }
}

/* ------------------------------ connections ------------------------------ */
/* the PC has closed it, or it is broken */
static void forget(int i)
{
    if (Conn[i].in != NULL) {
        (void)pbuf_free(Conn[i].in);
    }
    memset(&Conn[i], 0, sizeof(Conn[i]));
}

static void hang_up(int i, bool gently)
{
    struct tcp_pcb *pcb = Conn[i].pcb;
    if (pcb != NULL) {
        tcp_arg(pcb, NULL);
        tcp_recv(pcb, NULL);
        tcp_err(pcb, NULL);
        if (!gently || (tcp_close(pcb) != ERR_OK)) {
            tcp_abort(pcb);
        }
    }
    forget(i);
}

static err_t on_data(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    conn_t *c = arg;
    (void)pcb; (void)err;
    if (p == NULL) {
        c->gone = true;
    } else if (c->in == NULL) {
        c->in = p;
    } else {
        pbuf_cat(c->in, p);              /* never more than TCP_WND: it opens again when we have read */
    }
    return ERR_OK;
}

static void on_error(void *arg, err_t err)
{
    conn_t *c = arg;
    (void)err;
    c->pcb  = NULL;                      /* freed by lwIP already */
    c->gone = true;
}

static err_t on_connection(void *arg, struct tcp_pcb *pcb, err_t err)
{
    int replaced;
    (void)arg;
    if ((err != ERR_OK) || (pcb == NULL)) {
        return ERR_VAL;
    }
    int i = net_accept(&Net, time_us_64(), &replaced);
    if (i < 0) {
        tcp_abort(pcb);
        return ERR_ABRT;
    }
    if (replaced >= 0) {
        hang_up(replaced, false);
    }
    Conn[i] = (conn_t){ .pcb = pcb, .used = true };
    tcp_nagle_disable(pcb);
    ip_set_option(pcb, SOF_KEEPALIVE);
    tcp_arg(pcb, &Conn[i]);
    tcp_recv(pcb, on_data);
    tcp_err(pcb, on_error);
    return ERR_OK;
}

static void read_from(int i, uint64_t now)
{
    conn_t *c    = &Conn[i];
    u16_t   done = 0u;
    while ((c->in != NULL) && net_ready(&Net, i)) {
        net_feed(&Net, i, ((const char *)c->in->payload)[c->at++], now);
        done++;
        if (c->at == c->in->len) {
            struct pbuf *next = c->in->next;
            if (next != NULL) {
                pbuf_ref(next);
            }
            (void)pbuf_free(c->in);
            c->in = next;
            c->at = 0u;
        }
    }
    if ((done > 0u) && (c->pcb != NULL)) {
        tcp_recved(c->pcb, done);
    }
}

static void write_to(int i)
{
    conn_t *c = &Conn[i];
    size_t  n;
    bool    some = false;
    if (c->pcb == NULL) {
        return;
    }
    for (const char *s = net_output(&Net, i, &n); n > 0u; s = net_output(&Net, i, &n)) {
        size_t room = tcp_sndbuf(c->pcb);
        n = (n < room) ? n : room;
        if ((n == 0u) || (tcp_write(c->pcb, s, (u16_t)n, TCP_WRITE_FLAG_COPY) != ERR_OK)) {
            break;                       /* no room: next time */
        }
        net_sent(&Net, i, n);
        some = true;
    }
    if (some) {
        (void)tcp_output(c->pcb);
    }
}

static void on_question(void *arg, struct udp_pcb *pcb, struct pbuf *p, const ip_addr_t *from, u16_t port)
{
    char packet[8] = "", answer[96];
    (void)arg;
    net_found(&Net, packet, pbuf_copy_partial(p, packet, sizeof(packet), 0u), answer);
    (void)pbuf_free(p);
    struct pbuf *out = (answer[0] != '\0') ? pbuf_alloc(PBUF_TRANSPORT, (u16_t)strlen(answer), PBUF_RAM) : NULL;
    if (out != NULL) {
        memcpy(out->payload, answer, strlen(answer));
        (void)udp_sendto(pcb, out, from, port);
        (void)pbuf_free(out);
    }
}

void wifi_poll(void)
{
    uint64_t now = time_us_64();
    cyw43_arch_poll();
    join_poll(now);
    net_poll(&Net, now);
    for (int i = 0; i < (int)NET_SESSIONS; i++) {
        if (!Conn[i].used) {
            continue;
        }
        read_from(i, now);
        write_to(i);
        if (Conn[i].gone || net_over(&Net, i)) {
            net_closed(&Net, i);
            hang_up(i, !Conn[i].gone || (Conn[i].in == NULL));
        }
    }
}

/* ------------------------------ for net.c ------------------------------ */
static void random_bytes(uint8_t *to, size_t n)
{
    for (size_t i = 0u; i < n; i++) {
        to[i] = (uint8_t)get_rand_32();
    }
}

static net_state_t state(char ip[16], int *rssi)
{
    int32_t db = 0;
    if (Wifi.state == NET_UP) {
        (void)ip4addr_ntoa_r(netif_ip4_addr(&cyw43_state.netif[CYW43_ITF_STA]), ip, 16);
        (void)cyw43_wifi_get_rssi(&cyw43_state, &db);
    }
    *rssi = (int)db;
    return Wifi.state;
}

static const net_port_t Port = { random_bytes, store_save, join, state };

void wifi_init(lin_t *lin, const char *model, const char *firmware, void (*lock)(void), void (*unlock)(void))
{
    char           id[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];
    net_settings_t set;
    pico_get_unique_board_id_string(id, sizeof(id));
    (void)snprintf(Name, sizeof(Name), "LIN-%s", &id[strlen(id) - 4u]);
    net_init(&Net, &Port, Name, store_load(&set) ? &set : NULL, lin, model, firmware, lock, unlock);
    join(&Net.set);

    Door = tcp_new_ip_type(IPADDR_TYPE_V4);
    if ((Door != NULL) && (tcp_bind(Door, IP4_ADDR_ANY, NET_PORT) == ERR_OK)) {
        Door = tcp_listen_with_backlog(Door, 2u);
        tcp_accept(Door, on_connection);
    }
    Finder = udp_new();
    if ((Finder != NULL) && (udp_bind(Finder, IP4_ADDR_ANY, NET_PORT) == ERR_OK)) {
        udp_recv(Finder, on_question, NULL);
    }
}
