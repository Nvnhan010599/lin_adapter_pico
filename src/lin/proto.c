/* proto.c - see proto.h */
#include "proto.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define MAX_WORDS   5u
#define REPLY_ROOM  256u                 /* a line is only read when its answer is sure to fit */

static void lock(proto_t *p)   { if (p->lock != NULL)   { p->lock(); } }
static void unlock(proto_t *p) { if (p->unlock != NULL) { p->unlock(); } }

/* ------------------------------ output ------------------------------ */
static void put(proto_t *p, const char *fmt, ...)
{
    char    s[PROTO_LINE + 2u];
    va_list a;
    va_start(a, fmt);
    int n = vsnprintf(s, sizeof(s) - 1u, fmt, a);
    va_end(a);
    if ((n < 0) || ((size_t)n > sizeof(s) - 2u)) {
        return;
    }
    s[n++] = '\n';
    if (p->count + (size_t)n > PROTO_OUT) {
        return;                          /* callers check the room first */
    }
    for (int i = 0; i < n; i++) {
        p->out[(p->head + p->count) % PROTO_OUT] = s[i];
        p->count++;
    }
}

const char *proto_output(const proto_t *p, size_t *n)
{
    size_t end = PROTO_OUT - p->head;
    *n = (p->count < end) ? p->count : end;
    return &p->out[p->head];
}

void proto_sent(proto_t *p, size_t n)
{
    p->head  = (p->head + n) % PROTO_OUT;
    p->count -= n;
}

static void answer(proto_t *p, const char *cmd, lin_ret_t r)
{
    static const char *const code[] = { "", "STATE", "ROLE", "RANGE", "UNKNOWN", "FULL", "BUSY" };
    if (r == LIN_OK) {
        put(p, "OK %s", cmd);
    } else {
        put(p, "ERR %s %s", cmd, code[r]);
    }
}

/* ------------------------------ reading fields ------------------------------ */
static int hex_digit(char c)
{
    if ((c >= '0') && (c <= '9')) { return c - '0'; }
    if ((c >= 'A') && (c <= 'F')) { return c - 'A' + 10; }
    if ((c >= 'a') && (c <= 'f')) { return c - 'a' + 10; }
    return -1;
}

/* two hex digits */
static bool read_id(const char *s, uint8_t *id)
{
    if ((strlen(s) != 2u) || (hex_digit(s[0]) < 0) || (hex_digit(s[1]) < 0)) {
        return false;
    }
    *id = (uint8_t)(hex_digit(s[0]) * 16 + hex_digit(s[1]));
    return true;
}

static bool read_dec(const char *s, uint32_t *v)
{
    size_t n = strlen(s);
    if ((n == 0u) || (n > 9u)) {
        return false;
    }
    *v = 0u;
    for (; *s != '\0'; s++) {
        if ((*s < '0') || (*s > '9')) {
            return false;
        }
        *v = *v * 10u + (uint32_t)(*s - '0');
    }
    return true;
}

static bool read_data(const char *s, uint8_t *data, uint8_t *len)
{
    size_t n = strlen(s);
    if ((n == 0u) || (n > 16u) || ((n % 2u) != 0u)) {
        return false;
    }
    for (size_t i = 0u; i < n; i++) {
        int d = hex_digit(s[i]);
        if (d < 0) {
            return false;
        }
        data[i / 2u] = (uint8_t)(((i % 2u) == 0u) ? (d * 16) : (data[i / 2u] + d));
    }
    *len = (uint8_t)(n / 2u);
    return true;
}

/* fields between single spaces; 0 = not well formed */
static size_t split(char *line, char *w[MAX_WORDS])
{
    size_t n = 0u;
    char  *s = line;
    for (;;) {
        char *end = strchr(s, ' ');
        if ((n == MAX_WORDS) || (*s == '\0') || (end == s)) {
            return 0u;
        }
        w[n++] = s;
        if (end == NULL) {
            return n;
        }
        *end = '\0';
        s = end + 1;
    }
}

/* ------------------------------ commands ------------------------------ */
typedef enum { SYNTAX = 100, SILENT } more_t;    /* besides lin_ret_t; SILENT: answered already, or later */

static int cmd_hello(proto_t *p, char **w, uint64_t now)
{
    (void)now;
    lock(p);
    lin_close(p->lin);
    unlock(p);
    p->hello = (strcmp(w[1], PROTO_VERSION) == 0);
    if (p->hello) {
        put(p, "WELCOME %s %s %s", PROTO_VERSION, p->model, p->firmware);
    } else {
        put(p, "ERR HELLO VERSION");
    }
    return SILENT;
}

static int cmd_open(proto_t *p, char **w, uint64_t now)
{
    uint32_t   baud;
    lin_role_t role;
    if (!read_dec(w[1], &baud)) {
        return SYNTAX;
    }
    if (strcmp(w[2], "MON") == 0) {
        role = LIN_MON;
    } else if (strcmp(w[2], "SLAVE") == 0) {
        role = LIN_SLAVE;
    } else if (strcmp(w[2], "MASTER") == 0) {
        role = LIN_MASTER;
    } else {
        return SYNTAX;
    }
    return p->hello ? (int)lin_open(p->lin, baud, role, now) : (int)LIN_ERR_STATE;
}

static int cmd_close(proto_t *p, char **w, uint64_t now)
{
    (void)w; (void)now;
    if (!p->lin->open) {
        return LIN_ERR_STATE;
    }
    lin_close(p->lin);
    return LIN_OK;
}

static int cmd_frame(proto_t *p, char **w, uint64_t now)
{
    uint8_t  id;
    uint32_t len;
    (void)now;
    if (!read_id(w[1], &id) || !read_dec(w[2], &len) || ((strcmp(w[3], "E") != 0) && (strcmp(w[3], "C") != 0))) {
        return SYNTAX;
    }
    return lin_declare(p->lin, id, (uint8_t)((len > 255u) ? 255u : len), w[3][0] == 'E');
}

static int cmd_pub(proto_t *p, char **w, uint64_t now)
{
    uint8_t id, len, data[8];
    (void)now;
    if (!read_id(w[1], &id) || !read_data(w[2], data, &len)) {
        return SYNTAX;
    }
    return lin_publish(p->lin, id, data, len);
}

static int cmd_unpub(proto_t *p, char **w, uint64_t now)
{
    uint8_t id;
    (void)now;
    return read_id(w[1], &id) ? (int)lin_unpublish(p->lin, id) : (int)SYNTAX;
}

static bool read_table(const char *s, uint8_t *table)
{
    uint32_t t;
    if (!read_dec(s, &t)) {
        return false;
    }
    *table = (uint8_t)((t > 255u) ? 255u : t);
    return true;
}

static int cmd_slot(proto_t *p, char **w, uint64_t now)
{
    uint8_t  table, id = LIN_ID_NONE;
    uint32_t ms;
    (void)now;
    if (!read_table(w[1], &table) || !read_dec(w[3], &ms)) {
        return SYNTAX;
    }
    if (strcmp(w[2], "-") != 0) {
        if (!read_id(w[2], &id)) {
            return SYNTAX;
        }
        if (id > 0x3Fu) {
            return LIN_ERR_RANGE;        /* FF would be the sporadic slot */
        }
    }
    return lin_add_slot(p->lin, table, id, ms);
}

static int cmd_clear(proto_t *p, char **w, uint64_t now)
{
    uint8_t table;
    (void)now;
    return read_table(w[1], &table) ? (int)lin_clear(p->lin, table) : (int)SYNTAX;
}

static int cmd_run(proto_t *p, char **w, uint64_t now)
{
    uint8_t table;
    if (!read_table(w[1], &table)) {
        return SYNTAX;
    }
    lin_ret_t r = lin_run(p->lin, table, now);
    if (r == LIN_WAIT) {
        p->pending_run = table;
        return SILENT;
    }
    return r;
}

static int cmd_once(proto_t *p, char **w, uint64_t now)
{
    uint8_t id;
    (void)now;
    return read_id(w[1], &id) ? (int)lin_once(p->lin, id) : (int)SYNTAX;
}

static int cmd_sleep(proto_t *p, char **w, uint64_t now)
{
    (void)w; (void)now;
    return lin_sleep(p->lin);
}

static int cmd_wake(proto_t *p, char **w, uint64_t now)
{
    (void)w;
    return lin_wake(p->lin, now);
}

static int cmd_ping(proto_t *p, char **w, uint64_t now)
{
    (void)w;
    put(p, "PONG %llu", p->lin->open ? (unsigned long long)(now - p->lin->t0) : 0ull);
    return SILENT;
}

static const struct {
    const char *name;
    uint8_t     words;
    bool        locks;                   /* takes the lock itself */
    int       (*run)(proto_t *p, char **w, uint64_t now);
} Commands[] = {
    { "HELLO", 3u, true,  cmd_hello }, { "OPEN",  3u, false, cmd_open },  { "CLOSE", 1u, false, cmd_close },
    { "PING",  1u, false, cmd_ping },  { "FRAME", 4u, false, cmd_frame }, { "PUB",   3u, false, cmd_pub },
    { "UNPUB", 2u, false, cmd_unpub }, { "SLOT",  4u, false, cmd_slot },  { "CLEAR", 2u, false, cmd_clear },
    { "RUN",   2u, false, cmd_run },   { "ONCE",  2u, false, cmd_once },  { "SLEEP", 1u, false, cmd_sleep },
    { "WAKE",  1u, false, cmd_wake },
};

static void execute(proto_t *p, uint64_t now)
{
    char  *w[MAX_WORDS] = { NULL };
    size_t n = split(p->line, w);
    for (size_t i = 0u; i < sizeof(Commands) / sizeof(Commands[0]); i++) {
        if ((p->line[0] != '\0') && (strcmp(p->line, Commands[i].name) == 0)) {      /* split has cut off the first word */
            int r = SYNTAX;
            if (!p->too_long && (n == Commands[i].words)) {
                if (!Commands[i].locks) { lock(p); }
                r = Commands[i].run(p, w, now);
                if (!Commands[i].locks) { unlock(p); }
            }
            if (r == SYNTAX) {
                put(p, "ERR %s SYNTAX", Commands[i].name);
            } else if (r != SILENT) {
                answer(p, Commands[i].name, (lin_ret_t)r);
            } else {
                /* answered */
            }
            return;
        }
    }
    put(p, "ERR ? SYNTAX");
}

/* ------------------------------ input ------------------------------ */
bool proto_ready(const proto_t *p)
{
    return (p->pending_run == 0u) && (PROTO_OUT - p->count >= REPLY_ROOM);
}

void proto_feed(proto_t *p, char c, uint64_t now)
{
    if (c != '\n') {
        if (p->len < PROTO_LINE) {
            p->line[p->len++] = c;
        } else if (c != '\r') {
            p->too_long = true;
        } else {
            /* the end of a line of exactly the longest length */
        }
        return;
    }
    if ((p->len > 0u) && (p->line[p->len - 1u] == '\r')) {
        p->len--;
    }
    p->line[p->len] = '\0';
    p->last_line = now;
    execute(p, now);
    p->len      = 0u;
    p->too_long = false;
}

/* ------------------------------ events ------------------------------ */
static void put_event(proto_t *p, const lin_event_t *e)
{
    static const char *const result[] = { "OK", "NORESP", "SHORT", "CHK", "BIT", "PARITY", "SYNC" };
    unsigned long long ts = e->ts;
    switch (e->type) {
    case LIN_EV_WAKEUP:      put(p, "WAKEUP %llu", ts);      return;
    case LIN_EV_ASLEEP_CMD:  put(p, "ASLEEP %llu CMD", ts);  return;
    case LIN_EV_ASLEEP_IDLE: put(p, "ASLEEP %llu IDLE", ts); return;
    case LIN_EV_CONFLICT:    put(p, "CONFLICT %llu", ts);    return;
    case LIN_EV_NOBUS:       put(p, "NOBUS %llu", ts);       return;
    default:                 break;
    }
    char id[3] = "-", data[19] = "-";
    if (e->id != LIN_ID_NONE) {
        (void)snprintf(id, sizeof(id), "%02X", e->id & 0x3Fu);
    }
    for (uint8_t i = 0u; i < e->len; i++) {
        (void)snprintf(&data[2u * i], 3u, "%02X", e->data[i]);
    }
    put(p, "RX %llu %s %c %s %s %s", ts, id, e->cs, result[e->result], e->own ? "OWN" : "BUS", data);
}

void proto_poll(proto_t *p, uint64_t now)
{
    if (p->pending_run != 0u) {
        lock(p);
        lin_ret_t r = lin_run(p->lin, p->pending_run, now);
        unlock(p);
        if (r != LIN_WAIT) {
            p->pending_run = 0u;
            p->last_line   = now;        /* the PC could not say anything meanwhile */
            answer(p, "RUN", r);
        }
    } else if (now >= p->last_line + PROTO_WATCHDOG) {
        lock(p);
        lin_close(p->lin);
        unlock(p);
    } else {
        /* the PC is there */
    }
    while (PROTO_OUT - p->count >= 2u * REPLY_ROOM) {        /* leaves room for an answer */
        lin_event_t e;
        uint32_t    lost;
        lock(p);
        bool more = lin_event(p->lin, &e, &lost);
        unlock(p);
        if (more) {
            put_event(p, &e);
        }
        if (lost != 0u) {
            put(p, "LOST %lu", (unsigned long)lost);
        }
        if (!more) {
            break;
        }
    }
}

void proto_disconnect(proto_t *p)
{
    lock(p);
    lin_close(p->lin);
    p->lin->ev_count = 0u;
    p->lin->ev_lost  = 0u;
    unlock(p);
    p->hello       = false;
    p->len         = 0u;
    p->too_long    = false;
    p->pending_run = 0u;
    p->head        = 0u;
    p->count       = 0u;
}

void proto_init(proto_t *p, lin_t *lin, const char *model, const char *firmware, void (*lock_fn)(void), void (*unlock_fn)(void))
{
    memset(p, 0, sizeof(*p));
    p->lin      = lin;
    p->model    = model;
    p->firmware = firmware;
    p->lock     = lock_fn;
    p->unlock   = unlock_fn;
}
