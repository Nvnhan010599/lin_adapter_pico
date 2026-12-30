/* proto.c - see proto.h */
#include "proto.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define MAX_WORDS   6u
#define REPLY_ROOM  (PROTO_LINE + 1u) /* a line is only read when its answer is sure to fit */

/* the channel is open, and not by us */
static bool others(const proto_t *p) { return p->lin->open && (p->lin->owner != p); }

static void close_mine(proto_t *p)
{
    if (!others(p)) {
        lin_close(p->lin);
    }
}

static void lock(proto_t *p)   { if (p->lock != NULL)   { p->lock(); } }
static void unlock(proto_t *p) { if (p->unlock != NULL) { p->unlock(); } }

/* the pins are in use, and not by us */
static bool others_pins(const proto_t *p) { return (p->io != NULL) && p->io->on && (p->io->owner != p); }

static void pins_safe(proto_t *p)
{
    if ((p->io != NULL) && !others_pins(p)) {
        io_safe(p->io);
    }
}

/* ------------------------------ output ------------------------------ */
void proto_put(proto_t *p, const char *fmt, ...)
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
        proto_put(p, "OK %s", cmd);
    } else {
        proto_put(p, "ERR %s %s", cmd, code[r]);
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
typedef enum { SYNTAX = 100, SILENT } more_t;    /* besides lin_ret_t; SILENT: answered already */

static int cmd_hello(proto_t *p, char **w, uint64_t now)
{
    (void)now;
    lock(p);
    close_mine(p);
    unlock(p);
    pins_safe(p);
    p->hello = (strcmp(w[1], PROTO_VERSION) == 0);
    if (p->hello) {
        proto_put(p, "WELCOME %s %s %s", PROTO_VERSION, p->model, p->firmware);
    } else {
        proto_put(p, "ERR HELLO VERSION");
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
    if (!p->hello) {
        return LIN_ERR_STATE;
    }
    if (others(p)) {
        return LIN_ERR_BUSY;
    }
    lin_ret_t r = lin_open(p->lin, baud, role, now);
    if (r == LIN_OK) {
        p->lin->owner = p;
    }
    return r;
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

/* milliseconds, with one decimal if needed: 10 or 7.5 */
static bool read_ms(const char *s, uint32_t *us)
{
    char        whole[10];
    const char *dot = strchr(s, '.');
    size_t      n   = (dot != NULL) ? (size_t)(dot - s) : strlen(s);
    uint32_t    ms, tenth = 0u;
    if ((n > 5u) || ((dot != NULL) && ((strlen(dot) != 2u) || !read_dec(dot + 1, &tenth)))) {
        return false;
    }
    memcpy(whole, s, n);
    whole[n] = '\0';
    if (!read_dec(whole, &ms)) {
        return false;
    }
    *us = ms * 1000u + tenth * 100u;
    return true;
}

/* SLOT <table> <id> <ms>   or   SLOT <table> - <ms> [<id>,<id>...] */
static int cmd_slot(proto_t *p, char **w, uint64_t now)
{
    uint8_t    table;
    lin_slot_t slot = { .sporadic = (strcmp(w[2], "-") == 0) };
    (void)now;
    if (!read_table(w[1], &table) || !read_ms(w[3], &slot.us) || (!slot.sporadic && (w[4] != NULL))) {
        return SYNTAX;
    }
    if (!slot.sporadic) {
        slot.n = 1u;
        return read_id(w[2], &slot.id[0]) ? (int)lin_add_slot(p->lin, table, &slot) : (int)SYNTAX;
    }
    for (char *s = w[4]; s != NULL;) {
        char *comma = strchr(s, ',');
        if (comma != NULL) {
            *comma++ = '\0';
        }
        if (slot.n == LIN_SPORADIC) {
            return LIN_ERR_FULL;
        }
        if (!read_id(s, &slot.id[slot.n++])) {
            return SYNTAX;
        }
        s = comma;
    }
    return lin_add_slot(p->lin, table, &slot);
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
    return read_table(w[1], &table) ? (int)lin_run(p->lin, table, now) : (int)SYNTAX;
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

/* ------------------------------ pins ------------------------------ */
static int io_answer(io_ret_t r)
{
    static const lin_ret_t as[] = { LIN_OK, LIN_ERR_STATE, LIN_ERR_RANGE, LIN_ERR_UNKNOWN, LIN_ERR_BUSY };
    return (int)as[r];
}

/* PIN <gp> OFF | DI <UP|NONE> | DO <safe> | PWM <safe> <hz> | AI <ms> */
static int cmd_pin(proto_t *p, char **w, uint64_t now)
{
    uint32_t  pin, a = 0u, b = 0u;
    io_mode_t mode;
    size_t    n = 3u;
    while ((n < MAX_WORDS) && (w[n] != NULL)) {
        n++;
    }
    if (!read_dec(w[1], &pin)) {
        return SYNTAX;
    }
    if ((strcmp(w[2], "OFF") == 0) && (n == 3u)) {
        mode = IO_OFF;
    } else if ((strcmp(w[2], "DI") == 0) && (n == 4u) && ((strcmp(w[3], "UP") == 0) || (strcmp(w[3], "NONE") == 0))) {
        mode = IO_DI;
        b    = (w[3][0] == 'U') ? 1u : 0u;
    } else if ((strcmp(w[2], "DO") == 0) && (n == 4u) && read_dec(w[3], &a)) {
        mode = IO_DO;
    } else if ((strcmp(w[2], "PWM") == 0) && (n == 5u) && read_dec(w[3], &a) && read_dec(w[4], &b)) {
        mode = IO_PWM;
    } else if ((strcmp(w[2], "AI") == 0) && (n == 4u) && read_dec(w[3], &b)) {
        mode = IO_AI;
    } else {
        return SYNTAX;
    }
    if (p->io == NULL) {
        return LIN_ERR_UNKNOWN;
    }
    if (!p->hello) {
        return LIN_ERR_STATE;
    }
    if (others_pins(p)) {
        return LIN_ERR_BUSY;
    }
    p->io->owner = p;
    return io_answer(io_setup(p->io, pin, mode, a, b, now));
}

static int cmd_set(proto_t *p, char **w, uint64_t now)
{
    uint32_t pin, value;
    if (!read_dec(w[1], &pin) || !read_dec(w[2], &value)) {
        return SYNTAX;
    }
    if (p->io == NULL) {
        return LIN_ERR_UNKNOWN;
    }
    int r = others_pins(p) ? (int)LIN_ERR_STATE : io_answer(io_set(p->io, pin, value));
    if (r != (int)LIN_OK) {
        return r;
    }
    proto_put(p, "OK SET %llu", (unsigned long long)now);        /* the clock of IN: the way to the PC does not matter */
    return SILENT;
}

/* JOB <n> OFF | JOB <n> START <times> <period us> | JOB <n> RISE|FALL <gp> <times> */
static int cmd_job(proto_t *p, char **w, uint64_t now)
{
    uint32_t n, a = 0u, b = 0u;
    (void)now;
    if (!read_dec(w[1], &n) || (n == 0u)) {
        return SYNTAX;
    }
    bool off = strcmp(w[2], "OFF") == 0;
    bool start = strcmp(w[2], "START") == 0, rise = strcmp(w[2], "RISE") == 0, fall = strcmp(w[2], "FALL") == 0;
    if (off ? (w[3] != NULL) : (!(start || rise || fall) || (w[3] == NULL) || (w[4] == NULL) || !read_dec(w[3], &a) || !read_dec(w[4], &b))) {
        return SYNTAX;
    }
    if (p->io == NULL) {
        return LIN_ERR_UNKNOWN;
    }
    if (others_pins(p)) {
        return LIN_ERR_STATE;
    }
    if (off) {
        return io_answer(io_job_off(p->io, n - 1u));
    }
    return io_answer(start ? io_job(p->io, n - 1u, JOB_START, 0u, a, b) : io_job(p->io, n - 1u, rise ? JOB_RISE : JOB_FALL, a, b, 0u));
}

static int cmd_step(proto_t *p, char **w, uint64_t now)
{
    uint32_t n, us, pin, value;
    (void)now;
    if (!read_dec(w[1], &n) || (n == 0u) || !read_dec(w[2], &us) || !read_dec(w[3], &pin) || !read_dec(w[4], &value)) {
        return SYNTAX;
    }
    if (p->io == NULL) {
        return LIN_ERR_UNKNOWN;
    }
    return others_pins(p) ? (int)LIN_ERR_STATE : io_answer(io_step(p->io, n - 1u, us, pin, value));
}

static int cmd_go(proto_t *p, char **w, uint64_t now)
{
    uint32_t n;
    if (!read_dec(w[1], &n) || (n == 0u)) {
        return SYNTAX;
    }
    if (p->io == NULL) {
        return LIN_ERR_UNKNOWN;
    }
    return others_pins(p) ? (int)LIN_ERR_STATE : io_answer(io_go(p->io, n - 1u, now));
}

/* pairs of hex digits -> how many bytes, or -1 */
static int read_bytes(const char *s, uint8_t *to, size_t max)
{
    size_t n = strlen(s);
    if (((n % 2u) != 0u) || (n / 2u > max)) {
        return -1;
    }
    for (size_t i = 0u; i < n; i++) {
        int d = hex_digit(s[i]);
        if (d < 0) {
            return -1;
        }
        to[i / 2u] = (uint8_t)(((i % 2u) == 0u) ? (d * 16) : (to[i / 2u] + d));
    }
    return (int)(n / 2u);
}

/* the LIN channel for the handlers; bus: the proto_t that has loaded them */
static bool prog_heard(void *bus, vm_frame_t *f)
{
    proto_t    *p = bus;
    lin_heard_t h;
    if ((p == NULL) || (p->lin->heard_in == p->lin->heard_out)) {
        return false;                    /* looked at often: no lock for nothing */
    }
    lock(p);
    bool any = p->lin->open && (p->lin->owner == p) && lin_heard(p->lin, &h);
    unlock(p);
    if (any) {
        *f = (vm_frame_t){ .ts = h.at, .id = h.id, .len = h.len, .own = h.own };
        memcpy(f->data, h.data, 8u);
    }
    return any;
}

static int prog_publish(void *bus, uint8_t id, const uint8_t *data, uint8_t len)
{
    proto_t *p = bus;
    if (p == NULL) {
        return 0;
    }
    lock(p);
    bool ok   = p->lin->open && (p->lin->owner == p) && p->lin->frame[id].pub;
    bool same = ok && (memcmp(p->lin->frame[id].data, data, len) == 0);
    ok = ok && (lin_publish(p->lin, id, data, len) == LIN_OK);
    if (ok) {
        (void)lin_once(p->lin, id);      /* a sporadic frame wants its slot; to all others this means nothing */
    }
    unlock(p);
    return !ok ? 0 : same ? 1 : 2;
}

/* The handlers of scripts: OFF | CODE <offset> <hex> | VAR <n> <double> | HOOK <gp or 64 + LIN ID> <entry> | SEEN <id> <hex> | GO <length> <globals> */
static int cmd_prog(proto_t *p, char **w, uint64_t now)
{
    uint32_t a, b;
    uint8_t  data[PROTO_LINE / 2u];
    (void)now;
    if (p->io == NULL) {
        return LIN_ERR_UNKNOWN;
    }
    bool off = (strcmp(w[1], "OFF") == 0) && (w[2] == NULL);
    if (off && p->hello && !p->io->on) {
        p->io->owner = p;                /* handlers of LIN need no pin */
        p->io->on    = true;
    }
    if (others_pins(p) || !p->io->on) {
        return LIN_ERR_STATE;
    }
    vm_t *m = &p->io->vm;
    if (off) {
        vm_off(p->io);
        return LIN_OK;
    }
    if ((w[2] == NULL) || (w[3] == NULL) || !read_dec(w[2], &a)) {
        return SYNTAX;
    }
    bool var = strcmp(w[1], "VAR") == 0;
    if (m->on && !(var && (a == 0u))) {  /* number 0 is the clock of the PC: it is set again and again */
        return LIN_ERR_STATE;
    }
    if (var) {
        if (read_bytes(w[3], data, 8u) != 8) {
            return SYNTAX;
        }
        if (a >= VM_GLOBALS) {
            return LIN_ERR_RANGE;
        }
        if (p->io->port->guard != NULL) { p->io->port->guard(true); }
        memcpy(&m->g[a], data, 8u);
        memcpy(&m->said[a], data, 8u);
        if (p->io->port->guard != NULL) { p->io->port->guard(false); }
        return LIN_OK;
    }
    if (strcmp(w[1], "SEEN") == 0) {     /* what came over LIN before the program was there */
        int n = read_bytes(w[3], data, 8u);
        if (n < 1) {
            return SYNTAX;
        }
        if (a >= VM_IDS) {
            return LIN_ERR_RANGE;
        }
        m->last[a].len = (uint8_t)n;
        memcpy(m->last[a].data, data, (size_t)n);
        return LIN_OK;
    }
    if (strcmp(w[1], "CODE") == 0) {
        int n = read_bytes(w[3], data, sizeof(data));
        if (n < 0) {
            return SYNTAX;
        }
        if ((a > VM_CODE) || ((uint32_t)n > VM_CODE - a)) {
            return LIN_ERR_RANGE;
        }
        memcpy(&m->code[a], data, (size_t)n);
        return LIN_OK;
    }
    if (!read_dec(w[3], &b)) {
        return SYNTAX;
    }
    if (strcmp(w[1], "HOOK") == 0) {
        if (((a >= IO_PINS) && ((a < VM_LIN) || (a >= VM_LIN + VM_IDS))) || (b >= VM_CODE) || (m->hooks == VM_HOOKS)) {
            return LIN_ERR_RANGE;
        }
        m->hook[m->hooks].pin   = (uint8_t)a;
        m->hook[m->hooks].entry = (uint16_t)b;
        m->hooks++;
        return LIN_OK;
    }
    if (strcmp(w[1], "GO") == 0) {
        p->io->bus     = p;
        p->io->heard   = prog_heard;
        p->io->publish = prog_publish;
        return vm_go(p->io, a, b) ? (int)LIN_OK : (int)LIN_ERR_RANGE;
    }
    return SYNTAX;
}

/* doubles as the hex of their bytes: exact, and nothing to print on the Pico */
static void put_values(proto_t *p, const io_event_t *e)
{
    char  text[VM_VALUES * 17u + 1u];
    char *to = text;
    for (uint8_t i = 0u; i < e->n; i++) {
        uint8_t b[8];
        memcpy(b, &e->v[i], 8u);
        *to++ = ' ';
        for (uint8_t k = 0u; k < 8u; k++) {
            *to++ = "0123456789ABCDEF"[b[k] >> 4];
            *to++ = "0123456789ABCDEF"[b[k] & 15u];
        }
    }
    *to = '\0';
    if (e->what == (uint8_t)IO_VAR) {
        proto_put(p, "VAR %llu %u%s", (unsigned long long)e->ts, (unsigned)e->pin, text);
    } else {
        proto_put(p, "%s %llu %lu%s", (e->what == (uint8_t)IO_SAY) ? "SAY" : (e->what == (uint8_t)IO_PUB) ? "PUB" : "FAIL", (unsigned long long)e->ts, (unsigned long)e->value, text);
    }
}

static int cmd_time(proto_t *p, char **w, uint64_t now)
{
    (void)w;
    if ((p->io != NULL) && p->io->on && !others_pins(p)) {
        proto_put(p, "TIME %llu", (unsigned long long)now);
    } else {
        proto_put(p, "TIME -");
    }
    return SILENT;
}

static int cmd_ping(proto_t *p, char **w, uint64_t now)
{
    (void)w;
    if (p->lin->open && !others(p)) {
        proto_put(p, "PONG %llu", (unsigned long long)(now - p->lin->t0));
    } else {
        proto_put(p, "PONG -");
    }
    return SILENT;
}

static const struct {
    const char *name;
    uint8_t     words, optional;
    bool        locks;                   /* takes the lock itself, or needs none */
    int       (*run)(proto_t *p, char **w, uint64_t now);
} Commands[] = {
    { "HELLO", 3u, 0u, true,  cmd_hello }, { "OPEN",  3u, 0u, false, cmd_open },  { "CLOSE", 1u, 0u, false, cmd_close },
    { "PING",  1u, 0u, false, cmd_ping },  { "FRAME", 4u, 0u, false, cmd_frame }, { "PUB",   3u, 0u, false, cmd_pub },
    { "UNPUB", 2u, 0u, false, cmd_unpub }, { "SLOT",  4u, 1u, false, cmd_slot },  { "CLEAR", 2u, 0u, false, cmd_clear },
    { "RUN",   2u, 0u, false, cmd_run },   { "ONCE",  2u, 0u, false, cmd_once },  { "SLEEP", 1u, 0u, false, cmd_sleep },
    { "WAKE",  1u, 0u, false, cmd_wake },
    { "PIN",   3u, 2u, true,  cmd_pin },   { "SET",   3u, 0u, true,  cmd_set },   { "TIME",  1u, 0u, true,  cmd_time },
    { "JOB",   3u, 2u, true,  cmd_job },   { "STEP",  5u, 0u, true,  cmd_step },  { "GO",    2u, 0u, true,  cmd_go },
    { "PROG",  2u, 2u, true,  cmd_prog },
};

static void execute(proto_t *p, uint64_t now)
{
    if (p->line[0] == '\0' && !p->too_long) {
        return;                          /* an empty line: a PC ends the half line of another one with it */
    }
    char  *w[MAX_WORDS] = { NULL };
    size_t n = split(p->line, w);
    for (size_t i = 0u; i < sizeof(Commands) / sizeof(Commands[0]); i++) {
        if ((p->line[0] != '\0') && (strcmp(p->line, Commands[i].name) == 0)) {      /* split has cut off the first word */
            int r = SYNTAX;
            if (!p->too_long && (n >= Commands[i].words) && (n <= (size_t)Commands[i].words + Commands[i].optional)) {
                if (!Commands[i].locks) { lock(p); }
                /* HELLO, OPEN and PING know about it themselves; the pins do not belong to the channel */
                r = ((i > 1u) && !Commands[i].locks && (Commands[i].run != cmd_ping) && others(p)) ? (int)LIN_ERR_STATE : Commands[i].run(p, w, now);
                if (!Commands[i].locks) { unlock(p); }
            }
            if (r == SYNTAX) {
                proto_put(p, "ERR %s SYNTAX", Commands[i].name);
            } else if (r != SILENT) {
                answer(p, Commands[i].name, (lin_ret_t)r);
            } else {
                /* answered */
            }
            return;
        }
    }
    if (p->too_long || (n == 0u) || (p->more == NULL) || !p->more(p, w, n)) {
        proto_put(p, "ERR ? SYNTAX");
    }
}

/* ------------------------------ input ------------------------------ */
bool proto_ready(const proto_t *p)
{
    return PROTO_OUT - p->count >= REPLY_ROOM;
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
    case LIN_EV_WAKEUP:      proto_put(p, "WAKEUP %llu", ts);      return;
    case LIN_EV_ASLEEP_CMD:  proto_put(p, "ASLEEP %llu CMD", ts);  return;
    case LIN_EV_ASLEEP_IDLE: proto_put(p, "ASLEEP %llu IDLE", ts); return;
    case LIN_EV_CONFLICT:    proto_put(p, "CONFLICT %llu", ts);    return;
    case LIN_EV_NOBUS:       proto_put(p, "NOBUS %llu", ts);       return;
    default:                 break;
    }
    char id[3] = "-", data[19] = "-";
    if (e->id != LIN_ID_NONE) {
        (void)snprintf(id, sizeof(id), "%02X", e->id & 0x3Fu);
    }
    for (uint8_t i = 0u; i < e->len; i++) {
        (void)snprintf(&data[2u * i], 3u, "%02X", e->data[i]);
    }
    proto_put(p, "RX %llu %s %c %s %s %s", ts, id, e->cs, result[e->result], e->own ? "OWN" : "BUS", data);
}

void proto_poll(proto_t *p, uint64_t now)
{
    if (now >= p->last_line + PROTO_WATCHDOG) {
        lock(p);
        close_mine(p);
        unlock(p);
        pins_safe(p);
    }
    while ((p->lin->owner == p) && (PROTO_OUT - p->count >= 2u * REPLY_ROOM)) {    /* leaves room for an answer */
        lin_event_t e;
        uint32_t    lost;
        lock(p);
        bool more = lin_event(p->lin, &e, &lost);
        unlock(p);
        if (more) {
            put_event(p, &e);
        }
        if (lost != 0u) {
            proto_put(p, "LOST %lu", (unsigned long)lost);
        }
        if (!more) {
            break;
        }
    }
    io_event_t e;                        /* what does not fit now is not lost: the pin is looked at again */
    while ((p->io != NULL) && (p->io->owner == p) && (PROTO_OUT - p->count >= 2u * REPLY_ROOM) && io_event(p->io, &e, now)) {
        static const char *const what[] = { "IN", "OUT", "DONE" };
        if (e.what >= (uint8_t)IO_VAR) {
            put_values(p, &e);
            continue;
        }
        proto_put(p, "%s %llu %u %lu", what[e.what], (unsigned long long)e.ts, (unsigned)e.pin + ((e.what == (uint8_t)IO_DONE) ? 1u : 0u),
                  (unsigned long)e.value);
    }
}

void proto_disconnect(proto_t *p)
{
    lock(p);
    if (p->lin->owner == p) {
        lin_close(p->lin);
        p->lin->ev_count = 0u;
        p->lin->ev_lost  = 0u;
    }
    unlock(p);
    pins_safe(p);
    p->hello    = false;
    p->len      = 0u;
    p->too_long = false;
    p->head     = 0u;
    p->count    = 0u;
}

void proto_use_io(proto_t *p, io_t *io) { p->io = io; }

void proto_init(proto_t *p, lin_t *lin, const char *model, const char *firmware, void (*lock_fn)(void), void (*unlock_fn)(void))
{
    memset(p, 0, sizeof(*p));
    p->lin      = lin;
    p->model    = model;
    p->firmware = firmware;
    p->lock     = lock_fn;
    p->unlock   = unlock_fn;
}
