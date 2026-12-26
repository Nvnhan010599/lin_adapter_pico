/* net.c - see net.h */
#include "net.h"
#include "sha256.h"
#include <stdio.h>
#include <string.h>

static void to_hex(char *to, const uint8_t *from, size_t n)
{
    for (size_t i = 0u; i < n; i++) {
        (void)snprintf(&to[2u * i], 3u, "%02x", from[i]);
    }
    to[2u * n] = '\0';
}

/* text of 1..max bytes, written in hex; no zero in it */
static bool from_hex(const char *s, char *to, size_t max)
{
    size_t n = strlen(s);
    if ((n == 0u) || ((n % 2u) != 0u) || (n / 2u > max)) {
        return false;
    }
    for (size_t i = 0u; i < n; i += 2u) {
        unsigned v = 0u;
        for (size_t k = i; k < i + 2u; k++) {
            char c = s[k];
            v = v * 16u;
            if ((c >= '0') && (c <= '9'))      { v += (unsigned)(c - '0'); }
            else if ((c >= 'a') && (c <= 'f')) { v += (unsigned)(c - 'a') + 10u; }
            else if ((c >= 'A') && (c <= 'F')) { v += (unsigned)(c - 'A') + 10u; }
            else                               { return false; }
        }
        if (v == 0u) {
            return false;
        }
        to[i / 2u] = (char)v;
    }
    to[n / 2u] = '\0';
    return true;
}

/* ------------------------------ setting it up, over USB ------------------------------ */
/* Writing the flash stops the LIN loop for a moment: never while a channel is open */
static bool store(net_t *n, proto_t *p, const char *cmd, const net_settings_t *set)
{
    if (p->lin->open) {
        proto_put(p, "ERR %s STATE", cmd);
        return false;
    }
    if (!n->port->save(set)) {
        proto_put(p, "ERR %s FLASH", cmd);
        return false;
    }
    n->set = *set;
    return true;
}

static void cmd_wifi(net_t *n, proto_t *p, char **w, size_t words)
{
    net_settings_t set = n->set;
    memset(set.ssid, 0, sizeof(set.ssid));
    memset(set.pass, 0, sizeof(set.pass));
    if ((words != 2u) || (strcmp(w[1], "-") != 0)) {
        if ((words != 3u) || !from_hex(w[1], set.ssid, 32u)
            || ((strcmp(w[2], "-") != 0) && !from_hex(w[2], set.pass, 63u))) {
            proto_put(p, "ERR WIFI SYNTAX");
            return;
        }
        if ((set.pass[0] != '\0') && (strlen(set.pass) < 8u)) {
            proto_put(p, "ERR WIFI RANGE");
            return;
        }
    }
    if (store(n, p, "WIFI", &set)) {
        n->port->join(&n->set);
        proto_put(p, "OK WIFI");
    }
}

static void cmd_key(net_t *n, proto_t *p, char **w, size_t words)
{
    bool fresh = (words == 2u) && (strcmp(w[1], "NEW") == 0);
    if ((words > 1u) && !fresh) {
        proto_put(p, "ERR KEY SYNTAX");
        return;
    }
    if (fresh || !n->set.has_key) {
        net_settings_t set = n->set;
        n->port->random(set.key, sizeof(set.key));
        set.has_key = true;
        if (!store(n, p, "KEY", &set)) {
            return;
        }
        for (unsigned i = 0u; i < NET_SESSIONS; i++) {
            n->s[i].over = n->s[i].used;         /* they came with the old key */
        }
    }
    char hex[2u * NET_KEY + 1u];
    to_hex(hex, n->set.key, NET_KEY);
    proto_put(p, "OK KEY %s %s", n->name, hex);
}

static void cmd_net(net_t *n, proto_t *p, size_t words)
{
    static const char *const text[] = { "OFF", "JOINING", "UP", "BADPASS", "NOTFOUND", "FAILED" };
    char ip[16] = "-", ssid[65] = "-";
    int  rssi = 0;
    if (words != 1u) {
        proto_put(p, "ERR NET SYNTAX");
        return;
    }
    net_state_t state = n->port->state(ip, &rssi);
    if (n->set.ssid[0] != '\0') {
        to_hex(ssid, (const uint8_t *)n->set.ssid, strlen(n->set.ssid));
    }
    proto_put(p, "OK NET %s %s %d %s %s", text[state], ip, rssi, ssid, n->name);
}

bool net_command(proto_t *p, char **w, size_t words)
{
    net_t *n = p->more_ctx;
    if (strcmp(w[0], "WIFI") == 0) {
        cmd_wifi(n, p, w, words);
    } else if (strcmp(w[0], "KEY") == 0) {
        cmd_key(n, p, w, words);
    } else if (strcmp(w[0], "NET") == 0) {
        cmd_net(n, p, words);
    } else {
        return false;
    }
    return true;
}

/* ------------------------------ the lock ------------------------------ */
static void say(net_session_t *s, const char *a, const char *b)
{
    int n = snprintf(&s->out[s->out_len], sizeof(s->out) - s->out_len, "%s%s\n", a, b);
    if ((n > 0) && ((size_t)n < sizeof(s->out) - s->out_len)) {
        s->out_len += (size_t)n;
    }
}

/* who: "PC" or "LIN", so that nobody can send our own answer back to us */
static void proof(const net_t *n, const char *who, const char *nonce, const char *theirs, char hex[65])
{
    char    text[128];
    uint8_t mac[SHA256_SIZE];
    int     len = snprintf(text, sizeof(text), "%s %s %s %s", who, n->name, nonce, theirs);
    hmac_sha256(n->set.key, NET_KEY, text, (size_t)len, mac);
    to_hex(hex, mac, SHA256_SIZE);
}

static void refuse(net_session_t *s, const char *why)
{
    say(s, "ERR UNLOCK ", why);
    s->over = true;
}

/* UNLOCK <32 hex digits> <64 hex digits> */
static void unlock_line(net_t *n, net_session_t *s, uint64_t now)
{
    char  want[65];
    char *theirs = &s->line[7];
    if ((s->len != 7u + 32u + 1u + 64u) || (strncmp(s->line, "UNLOCK ", 7u) != 0) || (s->line[39] != ' ')) {
        refuse(s, "SYNTAX");
        return;
    }
    s->line[39] = '\0';
    proof(n, "PC", s->nonce, theirs, want);
    unsigned diff = 0u;
    for (unsigned i = 0u; i < 64u; i++) {        /* always all of them: the time tells nothing */
        diff |= (unsigned)(want[i] ^ s->line[40u + i]);
    }
    if ((diff != 0u) || !n->set.has_key) {
        refuse(s, "KEY");
        return;
    }
    for (unsigned i = 0u; i < NET_SESSIONS; i++) {
        if (n->s[i].open) {
            if (!n->s[i].over && (now < n->proto.last_line + PROTO_WATCHDOG)) {
                refuse(s, "BUSY");
                return;
            }
            n->s[i].open = false;                /* its PC is gone without a word */
            n->s[i].over = true;
            n->s[i].out_at = n->s[i].out_len;
        }
    }
    proto_disconnect(&n->proto);
    n->proto.last_line = now;
    s->open = true;
    proof(n, "LIN", s->nonce, theirs, want);
    say(s, "OK UNLOCK ", want);
}

int net_accept(net_t *n, uint64_t now, int *replaced)
{
    int at = -1;
    *replaced = -1;
    if (!n->set.has_key) {
        return -1;
    }
    for (unsigned i = 0u; i < NET_SESSIONS; i++) {
        if (!n->s[i].used) {
            at = (int)i;
            break;
        }
        if (!n->s[i].open && ((at < 0) || (n->s[i].since < n->s[at].since))) {
            at = (int)i;                         /* the oldest at the door */
        }
    }
    if (at < 0) {
        return -1;
    }
    if (n->s[at].used) {
        *replaced = at;
    }
    net_session_t *s = &n->s[at];
    uint8_t        r[16];
    char           nonce[sizeof(s->nonce)];
    memset(s, 0, sizeof(*s));
    s->used  = true;
    s->since = now;
    n->port->random(r, sizeof(r));
    to_hex(nonce, r, sizeof(r));
    memcpy(s->nonce, nonce, sizeof(nonce));
    s->out_len = (size_t)snprintf(s->out, sizeof(s->out), "LOCKED 1 %s %s\n", n->name, nonce);
    return at;
}

bool net_ready(const net_t *n, int i)
{
    return n->s[i].over || !n->s[i].open || proto_ready(&n->proto);
}

void net_feed(net_t *n, int i, char c, uint64_t now)
{
    net_session_t *s = &n->s[i];
    if (s->over) {
        return;
    }
    if (s->open) {
        proto_feed(&n->proto, c, now);
        return;
    }
    if (c != '\n') {
        if (s->len == PROTO_LINE) {
            refuse(s, "SYNTAX");
        } else if (c != '\r') {
            s->line[s->len++] = c;
        } else {
            /* \r\n is accepted */
        }
        return;
    }
    s->line[s->len] = '\0';
    if (s->len > 0u) {
        unlock_line(n, s, now);
    }
    s->len = 0u;
}

void net_poll(net_t *n, uint64_t now)
{
    for (unsigned i = 0u; i < NET_SESSIONS; i++) {
        net_session_t *s = &n->s[i];
        if (s->open && !s->over) {
            proto_poll(&n->proto, now);
            if (now >= n->proto.last_line + NET_SILENCE_US) {
                s->over = true;
            }
        } else if (s->used && !s->over && (now >= s->since + NET_UNLOCK_US)) {
            s->over = true;
        } else {
            /* nothing to do */
        }
    }
}

const char *net_output(const net_t *n, int i, size_t *len)
{
    const net_session_t *s = &n->s[i];
    if (s->out_at < s->out_len) {
        *len = s->out_len - s->out_at;
        return &s->out[s->out_at];
    }
    if (s->open && !s->over) {
        return proto_output(&n->proto, len);
    }
    *len = 0u;
    return s->out;
}

void net_sent(net_t *n, int i, size_t len)
{
    net_session_t *s = &n->s[i];
    if (s->out_at < s->out_len) {
        s->out_at += len;
    } else {
        proto_sent(&n->proto, len);
    }
}

bool net_over(const net_t *n, int i)
{
    return n->s[i].used && n->s[i].over && (n->s[i].out_at >= n->s[i].out_len);
}

void net_closed(net_t *n, int i)
{
    if (n->s[i].open) {
        proto_disconnect(&n->proto);
    }
    memset(&n->s[i], 0, sizeof(n->s[i]));
}

void net_found(const net_t *n, const char *packet, size_t len, char answer[96])
{
    answer[0] = '\0';
    if ((len >= 4u) && (memcmp(packet, "LIN?", 4u) == 0) && n->set.has_key) {
        (void)snprintf(answer, 96u, "LIN! %s %s %s %u", n->name, n->proto.model, n->proto.firmware, NET_PORT);
    }
}

void net_init(net_t *n, const net_port_t *port, const char *name, const net_settings_t *set, lin_t *lin,
              const char *model, const char *firmware, void (*lock)(void), void (*unlock)(void))
{
    memset(n, 0, sizeof(*n));
    n->port = port;
    n->name = name;
    if (set != NULL) {
        n->set = *set;
    }
    proto_init(&n->proto, lin, model, firmware, lock, unlock);
}
