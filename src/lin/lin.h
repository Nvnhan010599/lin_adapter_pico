/* lin.h - one LIN channel: monitor, slave or master. Knows no chip and no protocol to the PC.
 *
 * LIN is one wire: what we send comes back through the transceiver. So there is a single path for everything, the
 * received bytes, whether a byte is ours or not; it also shows when another node talks at the same time.
 *
 * lin_rx() and lin_step() run in the LIN loop (core 1), the commands in the USB loop (core 0): the caller puts a lock
 * around each call. All times in microseconds. */
#ifndef LIN_H
#define LIN_H

#include <stdbool.h>
#include <stdint.h>

#define LIN_TABLES      8u
#define LIN_SLOTS       32u
#define LIN_EVENTS      256u
#define LIN_SLOT_MAX_US 60000000u
#define LIN_SPORADIC    16u              /* frames that can share one sporadic slot */
#define LIN_HEARD       8u               /* good frames for the handlers of scripts */
#define LIN_ID_NONE     0xFFu
#define LIN_BAUD_MIN    1000u
#define LIN_BAUD_MAX    20000u

typedef enum { LIN_MON, LIN_SLAVE, LIN_MASTER } lin_role_t;

typedef enum {
    LIN_OK, LIN_ERR_STATE, LIN_ERR_ROLE, LIN_ERR_RANGE, LIN_ERR_UNKNOWN, LIN_ERR_FULL, LIN_ERR_BUSY
} lin_ret_t;

typedef enum { LIN_EV_RX, LIN_EV_WAKEUP, LIN_EV_ASLEEP_CMD, LIN_EV_ASLEEP_IDLE, LIN_EV_CONFLICT, LIN_EV_NOBUS } lin_event_type_t;

typedef enum { LIN_RES_OK, LIN_RES_NORESP, LIN_RES_SHORT, LIN_RES_CHK, LIN_RES_BIT, LIN_RES_PARITY, LIN_RES_SYNC } lin_result_t;

typedef struct {
    uint64_t ts;                         /* since lin_open; of a frame: start of its break */
    uint8_t  type;                       /* lin_event_type_t; the rest only for LIN_EV_RX */
    uint8_t  result;                     /* lin_result_t */
    uint8_t  id;                         /* LIN_ID_NONE: not received */
    char     cs;                         /* 'E', 'C', '-' unknown */
    bool     own;                        /* the response was ours */
    uint8_t  len;
    uint8_t  data[9];
} lin_event_t;

typedef struct {
    uint64_t at;                         /* the end of the frame, not since lin_open */
    uint8_t  id, len;
    bool     own;
    uint8_t  data[8];
} lin_heard_t;

/* What the channel needs from the chip */
typedef struct {
    void (*set_baud)(void *ctx, uint32_t baud);
    void (*tx)(void *ctx, uint8_t byte); /* after the byte being sent, without a gap */
    void (*low)(void *ctx, bool on);     /* pulls the wire low: break, wake-up pulse */
    void (*enable)(void *ctx, bool on);  /* transceiver awake or asleep */
} lin_port_t;

typedef struct {
    uint8_t len;                         /* 0: not declared */
    bool    enhanced;
    bool    pub;
    uint8_t data[8];
} lin_frame_t;

typedef struct {
    uint32_t us;
    bool     sporadic;                   /* sends the first of its frames that is waiting */
    uint8_t  n;
    uint8_t  id[LIN_SPORADIC];
} lin_slot_t;

typedef enum { ST_IDLE, ST_SYNC, ST_PID, ST_DATA } lin_state_t;
typedef enum { HDR_NONE, HDR_BREAK, HDR_DELIMITER, HDR_SYNC, HDR_PID } lin_header_t;

typedef struct {
    const lin_port_t *port;
    void       *ctx;
    bool        open;
    lin_role_t  role;
    uint32_t    baud;
    uint64_t    t0;                      /* lin_open */
    lin_frame_t frame[64];

    /* the frame on the wire */
    lin_state_t  st;
    lin_header_t hdr;                    /* our own header, step by step */
    uint64_t     hdr_at;                 /* its next step */
    bool         own_header;
    uint64_t     ts;
    uint64_t     deadline;
    uint8_t      id;
    uint8_t      len;                    /* 0: not declared, received until silence */
    bool         enhanced;
    bool         sending;                /* we send the response */
    bool         tx_wait;                /* its first byte waits for tx_at */
    uint64_t     tx_at;
    uint8_t      txbuf[9];
    uint8_t      rx[9];
    uint8_t      n;
    bool         rx_err;

    /* the bus */
    bool     asleep;
    bool     nobus;                      /* reported already */
    uint64_t activity;
    uint64_t foreign;                    /* last header of another master, 0 = none */
    uint64_t header;                     /* last header of anybody, 0 = none */
    uint64_t low_until;                  /* our wake-up pulse, 0 = none */
    uint64_t deaf_until;                 /* its echo */
    uint64_t hold_until;                 /* no header before that: we listen, or the slaves are starting */
    bool     unsure;                     /* nothing heard since lin_open: the slaves may sleep */

    /* master */
    lin_slot_t slot[LIN_TABLES][LIN_SLOTS];
    uint8_t    slots[LIN_TABLES];
    uint8_t    cur, req;                 /* running and requested table, 0 = none */
    uint8_t    idx;
    uint64_t   next_slot;
    bool       sleep_req, sleep_frame;
    bool       wake_after;               /* lin_wake came while the go-to-sleep command was on the wire */
    uint64_t   once;                     /* sporadic frames that wait, one bit for each ID */
    bool       once_frame;               /* the frame on the wire is one of them */

    /* for the LED: start of the last frame of each kind, 0 = none */
    uint64_t last_good, last_bad, last_silent;

    /* to the PC */
    lin_event_t ev[LIN_EVENTS];
    uint16_t    ev_head, ev_count;
    uint32_t    ev_lost;

    /* good frames once more, for whoever must answer before the next header; the oldest ones are given up */
    lin_heard_t       heard[LIN_HEARD];
    volatile uint32_t heard_in;
    uint32_t          heard_out;

    const void *owner;                   /* whoever has opened the channel; used by proto.c only */
} lin_t;

uint8_t lin_pid(uint8_t id);
uint8_t lin_checksum(uint8_t pid, bool enhanced, const uint8_t *data, uint8_t len);

void lin_init(lin_t *l, const lin_port_t *port, void *ctx);

/* from the wire */
void lin_rx(lin_t *l, uint8_t byte, bool brk, bool error, uint64_t now);
void lin_step(lin_t *l, uint64_t now);

/* commands */
lin_ret_t lin_open(lin_t *l, uint32_t baud, lin_role_t role, uint64_t now);
void      lin_close(lin_t *l);
lin_ret_t lin_declare(lin_t *l, uint8_t id, uint8_t len, bool enhanced);
lin_ret_t lin_publish(lin_t *l, uint8_t id, const uint8_t *data, uint8_t len);
lin_ret_t lin_unpublish(lin_t *l, uint8_t id);
lin_ret_t lin_add_slot(lin_t *l, uint8_t table, const lin_slot_t *slot);
lin_ret_t lin_clear(lin_t *l, uint8_t table);
lin_ret_t lin_run(lin_t *l, uint8_t table, uint64_t now);
lin_ret_t lin_once(lin_t *l, uint8_t id);
lin_ret_t lin_sleep(lin_t *l);
lin_ret_t lin_wake(lin_t *l, uint64_t now);

/* the oldest event; FALSE if there is none. *lost: events dropped since the last call because the queue was full */
bool lin_event(lin_t *l, lin_event_t *ev, uint32_t *lost);

/* the next good frame; needs no lin_event */
bool lin_heard(lin_t *l, lin_heard_t *h);

#endif
