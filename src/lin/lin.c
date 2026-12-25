/* lin.c - see lin.h */
#include "lin.h"
#include <string.h>

#define BREAK_BITS      14u              /* LIN asks for at least 13 */
#define DELIMITER_BITS  2u               /* at least 1 */
#define RESPONSE_SPACE  2u               /* the last byte is reported in the middle of its stop bit: do not cut that off */
#define ECHO_BITS       30u              /* our own byte comes back after 10 */
#define GAP_BITS        40u              /* undeclared frame: silence that ends it */
#define IDLE_SLEEP_US   4000000u
#define LISTEN_US       500000u          /* before the first header of a master */
#define WAKE_PULSE_US   1000u            /* 250 us to 5 ms */
#define WAKE_START_US   100000u          /* what a slave may take to start */
#define ID_MASTER_REQ   0x3Cu
#define ID_SLAVE_RESP   0x3Du

static uint64_t bits(const lin_t *l, uint32_t n)
{
    return ((uint64_t)n * 1000000u + l->baud - 1u) / l->baud;
}

uint8_t lin_pid(uint8_t id)
{
    uint8_t p0 = (uint8_t)((id ^ (id >> 1) ^ (id >> 2) ^ (id >> 4)) & 1u);
    uint8_t p1 = (uint8_t)(~((id >> 1) ^ (id >> 3) ^ (id >> 4) ^ (id >> 5)) & 1u);
    return (uint8_t)(id | (p0 << 6) | (p1 << 7));
}

uint8_t lin_checksum(uint8_t pid, bool enhanced, const uint8_t *data, uint8_t len)
{
    uint16_t sum = enhanced ? pid : 0u;
    for (uint8_t i = 0u; i < len; i++) {
        sum = (uint16_t)(sum + data[i]);
        if (sum > 0xFFu) {
            sum = (uint16_t)(sum - 0xFFu);
        }
    }
    return (uint8_t)~sum;
}

/* ------------------------------ events ------------------------------ */
static lin_event_t *new_event(lin_t *l, lin_event_type_t type, uint64_t at)
{
    static lin_event_t dropped;
    lin_event_t *e = &dropped;
    if (l->ev_count < LIN_EVENTS) {
        e = &l->ev[(l->ev_head + l->ev_count) % LIN_EVENTS];
        l->ev_count++;
    } else {
        l->ev_lost++;
    }
    memset(e, 0, sizeof(*e));
    e->type = (uint8_t)type;
    e->ts   = (at > l->t0) ? (at - l->t0) : 0u;
    return e;
}

bool lin_event(lin_t *l, lin_event_t *ev, uint32_t *lost)
{
    *lost = l->ev_lost;
    l->ev_lost = 0u;
    if (l->ev_count == 0u) {
        return false;
    }
    *ev = l->ev[l->ev_head];
    l->ev_head = (uint16_t)((l->ev_head + 1u) % LIN_EVENTS);
    l->ev_count--;
    return true;
}

/* The frame is over */
static void report(lin_t *l, lin_result_t result, uint8_t id, char cs, uint8_t len)
{
    lin_event_t *e = new_event(l, LIN_EV_RX, l->ts);
    e->result = (uint8_t)result;
    e->id     = id;
    e->cs     = cs;
    e->own    = l->sending;
    e->len    = len;
    memcpy(e->data, l->rx, len);
    l->st      = ST_IDLE;
    l->hdr     = HDR_NONE;
    l->sending = false;
    l->sleep_frame = false;
}

static void no_bus(lin_t *l, uint64_t now)
{
    if (!l->nobus) {
        l->nobus = true;
        (void)new_event(l, LIN_EV_NOBUS, now);
    }
    l->st      = ST_IDLE;
    l->hdr     = HDR_NONE;
    l->sending = false;
    l->sleep_frame = false;
}

/* ------------------------------ the response ------------------------------ */
static char model(const lin_t *l)
{
    return (l->len == 0u) ? '-' : (l->enhanced ? 'E' : 'C');
}

/* every byte that can come has come */
static void complete(lin_t *l, uint64_t now)
{
    uint8_t      len = (uint8_t)(l->n - 1u);
    uint8_t      pid = lin_pid(l->id);
    char         cs  = model(l);
    lin_result_t res = LIN_RES_CHK;
    if (l->rx_err) {
        /* a damaged byte: the checksum may still fit by chance */
    } else if (cs != '-') {
        res = (l->rx[len] == lin_checksum(pid, l->enhanced, l->rx, len)) ? LIN_RES_OK : LIN_RES_CHK;
    } else if (l->rx[len] == lin_checksum(pid, true, l->rx, len)) {
        cs  = 'E';
        res = LIN_RES_OK;
    } else if (l->rx[len] == lin_checksum(pid, false, l->rx, len)) {
        cs  = 'C';
        res = LIN_RES_OK;
    } else {
        len = l->n;                      /* nobody knows which byte is the checksum: show them all */
    }
    bool sleep = (res == LIN_RES_OK) && (l->id == ID_MASTER_REQ) && (len == 8u) && (l->rx[0] == 0u);
    report(l, res, l->id, cs, len);
    if (sleep) {
        l->asleep = true;
        l->cur    = 0u;
        l->req    = 0u;
        (void)new_event(l, LIN_EV_ASLEEP_CMD, now);
    }
}

/* the time is over, or the next break is here */
static void incomplete(lin_t *l, uint64_t now)
{
    if (l->n == 0u) {
        report(l, LIN_RES_NORESP, l->id, model(l), 0u);
    } else if ((l->len == 0u) && (l->n > 1u)) {
        complete(l, now);                /* not declared: silence is its normal end */
    } else {
        report(l, LIN_RES_SHORT, l->id, model(l), l->n);
    }
}

static void start_response(lin_t *l, uint64_t now)
{
    static const uint8_t go_to_sleep[8] = { 0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu };
    const lin_frame_t *f = &l->frame[l->id];
    bool may = (l->role == LIN_SLAVE) || ((l->role == LIN_MASTER) && l->own_header);
    l->st       = ST_DATA;
    l->n        = 0u;
    l->rx_err   = false;
    l->len      = f->len;
    l->enhanced = f->enhanced;
    l->sending  = may && (l->sleep_frame || f->pub);
    if (l->sending) {
        if (l->sleep_frame) {
            l->len      = 8u;
            l->enhanced = false;
        }
        /* a copy: a new lin_publish counts from the next header on */
        memcpy(l->txbuf, l->sleep_frame ? go_to_sleep : f->data, l->len);
        l->txbuf[l->len] = lin_checksum(lin_pid(l->id), l->enhanced, l->txbuf, l->len);
        l->tx_wait  = true;
        l->tx_at    = now + (l->own_header ? 0u : bits(l, RESPONSE_SPACE));
        l->deadline = l->tx_at + bits(l, ECHO_BITS);
    } else {
        /* LIN: the response may take 1.4 times its nominal length */
        uint32_t bytes = ((l->len == 0u) ? 8u : l->len) + 1u;
        l->deadline = now + bits(l, 14u * bytes + 10u);
    }
}

static void response_byte(lin_t *l, uint8_t byte, bool error, uint64_t now)
{
    l->rx[l->n++] = byte;
    if (l->sending) {
        if (l->tx_wait || error || (byte != l->txbuf[l->n - 1u])) {
            report(l, LIN_RES_BIT, l->id, model(l), l->n);       /* another node talks too: be quiet */
        } else if (l->n == l->len + 1u) {
            complete(l, now);
        } else {
            l->port->tx(l->ctx, l->txbuf[l->n]);
            l->deadline = now + bits(l, ECHO_BITS);
        }
        return;
    }
    l->rx_err = l->rx_err || error;
    if (l->n == ((l->len == 0u) ? 9u : l->len + 1u)) {
        complete(l, now);
    } else if (l->len == 0u) {
        l->deadline = now + bits(l, GAP_BITS);
    } else {
        /* the deadline of the whole response stays */
    }
}

/* ------------------------------ the header ------------------------------ */
static void start_header(lin_t *l, uint8_t id, uint64_t now)
{
    l->asleep     = false;
    l->activity   = now;
    l->own_header = true;
    l->id         = id;
    l->ts         = now;
    l->n          = 0u;
    l->st         = ST_IDLE;
    l->hdr        = HDR_BREAK;
    l->hdr_at     = now + bits(l, BREAK_BITS);
    l->port->low(l->ctx, true);
}

static void header_step(lin_t *l, uint64_t now)
{
    if (now < l->hdr_at) {
        return;
    }
    if (l->hdr == HDR_BREAK) {
        l->port->low(l->ctx, false);
        l->hdr    = HDR_DELIMITER;
        l->hdr_at = now + bits(l, DELIMITER_BITS);
    } else if (l->hdr == HDR_DELIMITER) {
        l->hdr      = HDR_SYNC;
        l->st       = ST_SYNC;
        l->deadline = now + bits(l, ECHO_BITS);
        l->port->tx(l->ctx, 0x55u);
    } else {
        /* waiting for the echo of sync or PID */
    }
}

static void break_received(lin_t *l, uint64_t now)
{
    if ((l->hdr == HDR_BREAK) || (l->hdr == HDR_DELIMITER)) {
        return;                          /* ours */
    }
    if ((l->st == ST_DATA) && l->sending) {
        report(l, LIN_RES_BIT, l->id, model(l), l->n);           /* somebody pulls our response low */
    } else if (l->st == ST_DATA) {
        incomplete(l, now);
    } else {
        /* no frame to finish */
    }
    l->hdr        = HDR_NONE;
    l->sending    = false;
    l->sleep_frame = false;
    l->own_header = false;
    l->n          = 0u;
    l->st         = ST_SYNC;
    l->ts         = now - bits(l, 10u);  /* the UART reports a break after 10 low bits */
    l->deadline   = now + bits(l, 60u);
}

static void sync_received(lin_t *l, uint8_t byte, bool error, uint64_t now)
{
    if ((byte != 0x55u) || error) {
        if (l->own_header) {
            report(l, LIN_RES_BIT, l->id, '-', 0u);
        } else {
            report(l, LIN_RES_SYNC, LIN_ID_NONE, '-', 0u);
        }
        return;
    }
    l->st       = ST_PID;
    l->deadline = now + bits(l, l->own_header ? ECHO_BITS : 60u);
    if (l->own_header) {
        l->hdr = HDR_PID;
        l->port->tx(l->ctx, lin_pid(l->id));
        return;
    }
    l->foreign = now;
    if ((l->role == LIN_MASTER) && ((l->cur != 0u) || (l->req != 0u) || l->sleep_req)) {
        l->cur       = 0u;               /* two masters: give way */
        l->req       = 0u;
        l->sleep_req = false;
        l->onces     = 0u;
        (void)new_event(l, LIN_EV_CONFLICT, l->ts);
    }
}

static void pid_received(lin_t *l, uint8_t byte, bool error, uint64_t now)
{
    uint8_t id = byte & 0x3Fu;
    if (l->own_header && (error || (byte != lin_pid(l->id)))) {
        report(l, LIN_RES_BIT, l->id, '-', 0u);
        return;
    }
    if (error || (lin_pid(id) != byte)) {
        report(l, LIN_RES_PARITY, id, '-', 0u);
        return;
    }
    l->hdr    = HDR_NONE;
    l->id     = id;
    l->header = now;
    start_response(l, now);
}

void lin_rx(lin_t *l, uint8_t byte, bool brk, bool error, uint64_t now)
{
    if (!l->open || (now < l->deaf_until)) {
        return;
    }
    l->activity = now;
    l->nobus    = false;
    if (l->asleep) {                     /* a pulse, or the break of a master that has started */
        l->asleep = false;
        (void)new_event(l, LIN_EV_WAKEUP, now);
    }
    if (brk) {
        break_received(l, now);
    } else if (l->st == ST_SYNC) {
        sync_received(l, byte, error, now);
    } else if (l->st == ST_PID) {
        pid_received(l, byte, error, now);
    } else if (l->st == ST_DATA) {
        response_byte(l, byte, error, now);
    } else {
        /* a byte without a header: a short wake-up pulse, or the rest of something broken */
    }
}

/* ------------------------------ the schedule of the master ------------------------------ */
static uint8_t take_once(lin_t *l)
{
    if (l->onces == 0u) {
        return LIN_ID_NONE;
    }
    uint8_t id = l->once[0];
    l->onces--;
    memmove(&l->once[0], &l->once[1], l->onces);
    return id;
}

static void master_step(lin_t *l, uint64_t now)
{
    if (now < l->hold_until) {
        return;
    }
    if ((l->cur != 0u) && (now < l->next_slot)) {
        return;
    }
    if (l->hdr != HDR_NONE) {
        return;
    }
    if (l->st == ST_DATA) {
        if (l->sending || !l->own_header) {
            return;                      /* never into a response that is going out */
        }
        incomplete(l, now);              /* its slot is over */
    } else if (l->st != ST_IDLE) {
        return;
    }
    if (l->sleep_req) {
        l->sleep_req   = false;
        l->sleep_frame = true;
        l->cur         = 0u;
        l->req         = 0u;
        start_header(l, ID_MASTER_REQ, now);
        return;
    }
    if (l->req != l->cur) {
        l->next_slot = (l->cur == 0u) ? now : l->next_slot;
        l->cur = l->req;
        l->idx = 0u;
    }
    if (l->cur == 0u) {
        return;
    }
    const lin_slot_t *s = &l->slot[l->cur - 1u][l->idx];
    uint64_t len = (uint64_t)s->ms * 1000u;
    l->idx = (uint8_t)((l->idx + 1u) % l->slots[l->cur - 1u]);
    l->next_slot += len;                 /* from slot to slot, so that small delays do not add up */
    if (l->next_slot <= now) {
        l->next_slot = now + len;
    }
    uint8_t id = (s->id == LIN_ID_NONE) ? take_once(l) : s->id;
    if (id != LIN_ID_NONE) {
        start_header(l, id, now);
    }
}

void lin_step(lin_t *l, uint64_t now)
{
    if (!l->open) {
        return;
    }
    if ((l->low_until != 0u) && (now >= l->low_until)) {
        l->low_until = 0u;
        l->port->low(l->ctx, false);
    }
    if (l->hdr != HDR_NONE) {
        header_step(l, now);
    }
    if ((l->st == ST_DATA) && l->sending && l->tx_wait && (now >= l->tx_at)) {
        l->tx_wait = false;
        l->port->tx(l->ctx, l->txbuf[0]);
    }
    if ((l->st != ST_IDLE) && (now >= l->deadline)) {
        if (l->sending || (l->hdr != HDR_NONE)) {
            no_bus(l, now);              /* we do not hear ourselves */
        } else if (l->st == ST_DATA) {
            incomplete(l, now);
        } else {
            l->st = ST_IDLE;             /* a long low without a header: a wake-up pulse on a bus that is awake */
        }
    }
    if (l->role == LIN_MASTER) {
        master_step(l, now);
    }
    if (!l->asleep && (l->st == ST_IDLE) && (l->hdr == HDR_NONE) && (now >= l->activity + IDLE_SLEEP_US)) {
        l->asleep = true;
        (void)new_event(l, LIN_EV_ASLEEP_IDLE, now);
    }
}

/* ------------------------------ commands ------------------------------ */
void lin_init(lin_t *l, const lin_port_t *port, void *ctx)
{
    memset(l, 0, sizeof(*l));
    l->port = port;
    l->ctx  = ctx;
}

lin_ret_t lin_open(lin_t *l, uint32_t baud, lin_role_t role, uint64_t now)
{
    if ((baud < LIN_BAUD_MIN) || (baud > LIN_BAUD_MAX)) {
        return LIN_ERR_RANGE;
    }
    lin_close(l);
    lin_init(l, l->port, l->ctx);
    l->baud     = baud;
    l->role     = role;
    l->t0       = now;
    l->activity = now;
    l->frame[ID_MASTER_REQ].len = 8u;    /* the same on every LIN bus; classic checksum */
    l->frame[ID_SLAVE_RESP].len = 8u;
    l->port->set_baud(l->ctx, baud);
    l->port->enable(l->ctx, true);
    l->deaf_until = now + 1000u;         /* the transceiver wakes up */
    l->open = true;
    return LIN_OK;
}

void lin_close(lin_t *l)
{
    if (l->open) {
        l->open = false;
        l->port->low(l->ctx, false);
        l->port->enable(l->ctx, false);
    }
}

lin_ret_t lin_declare(lin_t *l, uint8_t id, uint8_t len, bool enhanced)
{
    if (!l->open) {
        return LIN_ERR_STATE;
    }
    if ((id > 0x3Fu) || (len < 1u) || (len > 8u)) {
        return LIN_ERR_RANGE;
    }
    if (l->frame[id].len != len) {
        l->frame[id].pub = false;        /* its data has the wrong length now */
    }
    l->frame[id].len      = len;
    l->frame[id].enhanced = enhanced;
    return LIN_OK;
}

lin_ret_t lin_publish(lin_t *l, uint8_t id, const uint8_t *data, uint8_t len)
{
    if (!l->open) {
        return LIN_ERR_STATE;
    }
    if (l->role == LIN_MON) {
        return LIN_ERR_ROLE;
    }
    if (id > 0x3Fu) {
        return LIN_ERR_RANGE;
    }
    if (l->frame[id].len == 0u) {
        return LIN_ERR_UNKNOWN;
    }
    if (l->frame[id].len != len) {
        return LIN_ERR_RANGE;
    }
    memcpy(l->frame[id].data, data, len);
    l->frame[id].pub = true;
    return LIN_OK;
}

lin_ret_t lin_unpublish(lin_t *l, uint8_t id)
{
    if (!l->open) {
        return LIN_ERR_STATE;
    }
    if (l->role == LIN_MON) {
        return LIN_ERR_ROLE;
    }
    if (id > 0x3Fu) {
        return LIN_ERR_RANGE;
    }
    if (!l->frame[id].pub) {
        return LIN_ERR_UNKNOWN;
    }
    l->frame[id].pub = false;
    for (uint8_t i = 0u; i < l->onces; i++) {
        if (l->once[i] == id) {
            l->onces--;
            memmove(&l->once[i], &l->once[i + 1u], (size_t)(l->onces - i));
            break;
        }
    }
    return LIN_OK;
}

static lin_ret_t master_table(const lin_t *l, uint8_t table)
{
    if (!l->open) {
        return LIN_ERR_STATE;
    }
    if (l->role != LIN_MASTER) {
        return LIN_ERR_ROLE;
    }
    return (table > LIN_TABLES) ? LIN_ERR_RANGE : LIN_OK;
}

lin_ret_t lin_add_slot(lin_t *l, uint8_t table, uint8_t id, uint32_t ms)
{
    lin_ret_t r = master_table(l, table);
    if (r != LIN_OK) {
        return r;
    }
    if ((table == 0u) || (ms == 0u) || (ms > 65535u) || ((id > 0x3Fu) && (id != LIN_ID_NONE))) {
        return LIN_ERR_RANGE;
    }
    if (id != LIN_ID_NONE) {
        if (l->frame[id].len == 0u) {
            return LIN_ERR_UNKNOWN;
        }
        if ((uint64_t)ms * 1000u < bits(l, 14u * (34u + 10u * (l->frame[id].len + 1u)) / 10u)) {
            return LIN_ERR_RANGE;        /* the longest frame would run into the next slot */
        }
    }
    if (l->slots[table - 1u] >= LIN_SLOTS) {
        return LIN_ERR_FULL;
    }
    l->slot[table - 1u][l->slots[table - 1u]++] = (lin_slot_t){ id, (uint16_t)ms };
    return LIN_OK;
}

lin_ret_t lin_clear(lin_t *l, uint8_t table)
{
    lin_ret_t r = master_table(l, table);
    if (r != LIN_OK) {
        return r;
    }
    if (table == 0u) {
        return LIN_ERR_RANGE;
    }
    if ((table == l->cur) || (table == l->req)) {
        return LIN_ERR_STATE;            /* running */
    }
    l->slots[table - 1u] = 0u;
    return LIN_OK;
}

lin_ret_t lin_run(lin_t *l, uint8_t table, uint64_t now)
{
    lin_ret_t r = master_table(l, table);
    if (r != LIN_OK) {
        return r;
    }
    if (table != 0u) {
        if (l->slots[table - 1u] == 0u) {
            return LIN_ERR_UNKNOWN;
        }
        if ((l->foreign != 0u) && (now < l->foreign + LISTEN_US)) {
            return LIN_ERR_BUSY;
        }
        if (now < l->t0 + LISTEN_US) {
            return LIN_WAIT;
        }
    }
    l->req = table;
    return LIN_OK;
}

lin_ret_t lin_once(lin_t *l, uint8_t id)
{
    lin_ret_t r = master_table(l, 0u);
    if (r != LIN_OK) {
        return r;
    }
    if (id > 0x3Fu) {
        return LIN_ERR_RANGE;
    }
    if (!l->frame[id].pub) {
        return LIN_ERR_UNKNOWN;
    }
    for (uint8_t i = 0u; i < l->onces; i++) {
        if (l->once[i] == id) {
            return LIN_OK;               /* waiting already: it will carry the newest data */
        }
    }
    l->once[l->onces++] = id;            /* 64 places for 64 IDs */
    return LIN_OK;
}

lin_ret_t lin_sleep(lin_t *l)
{
    lin_ret_t r = master_table(l, 0u);
    if (r == LIN_OK) {
        l->sleep_req = true;
    }
    return r;
}

lin_ret_t lin_wake(lin_t *l, uint64_t now)
{
    if (!l->open) {
        return LIN_ERR_STATE;
    }
    if (l->role == LIN_MON) {
        return LIN_ERR_ROLE;
    }
    bool awake = (l->st != ST_IDLE) || (l->hdr != HDR_NONE) || (l->low_until != 0u) ||
                 (!l->asleep && (l->header != 0u) && (now < l->header + WAKE_START_US));
    if (!awake) {
        l->port->low(l->ctx, true);
        l->low_until  = now + WAKE_PULSE_US;
        l->deaf_until = l->low_until + bits(l, 12u);
        l->hold_until = l->low_until + WAKE_START_US;
        l->activity   = now;
        l->asleep     = false;
    }
    return LIN_OK;
}
