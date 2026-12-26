/* sim.c - see sim.h */
#include "sim.h"
#include <string.h>

#define NODES       2u
#define ADAPTER     0u
#define ECU         1u
#define FIFO        16u
#define BYTE_BITS   10u
#define CHANGE_US   100000u              /* the values of the seats move this often */

enum { LAMP = 0x10, CHIME = 0x11, CALIB = 0x12, SEAT_DRV = 0x20, SEAT_PASS = 0x21, KEYS = 0x22 };
enum { OPEN = 0, LATCHED = 1, UNKNOWN = 3 };

/* ------------------------------ the bus ------------------------------ */
typedef struct {
    lin_t   *lin;
    bool     awake;
    bool     low;                        /* pulls the wire low */
    uint8_t  fifo[FIFO];
    uint8_t  n;
    bool     sending;                    /* fifo[0] is on the wire */
    uint64_t start;
} node_t;

static struct {
    node_t   node[NODES];
    uint64_t now;
    uint32_t baud;
    bool     low, brk;                   /* somebody pulls it low; long enough for a break */
    uint64_t low_at;
} Bus;

static lin_t Ecu;

static uint32_t bits(uint32_t n) { return (n * 1000000u) / Bus.baud; }

static void port_baud(uint32_t baud)          { Bus.baud = baud; }
static void port_low(node_t *n, bool on)      { n->low = on; }
static void port_enable(node_t *n, bool on)
{
    n->awake   = on;
    n->low     = false;
    n->n       = 0u;
    n->sending = false;
}
static void port_tx(node_t *n, uint8_t byte)
{
    if (n->awake && (n->n < FIFO)) {
        n->fifo[n->n++] = byte;
    }
}

static void a_baud(void *c, uint32_t b)  { (void)c; port_baud(b); }
static void a_tx(void *c, uint8_t b)     { (void)c; port_tx(&Bus.node[ADAPTER], b); }
static void a_low(void *c, bool on)      { (void)c; port_low(&Bus.node[ADAPTER], on); }
static void a_enable(void *c, bool on)   { (void)c; port_enable(&Bus.node[ADAPTER], on); }
const lin_port_t Sim_Port = { a_baud, a_tx, a_low, a_enable };

static void e_tx(void *c, uint8_t b)     { (void)c; port_tx(&Bus.node[ECU], b); }
static void e_low(void *c, bool on)      { (void)c; port_low(&Bus.node[ECU], on); }
static void e_enable(void *c, bool on)   { (void)c; port_enable(&Bus.node[ECU], on); }
static const lin_port_t Ecu_Port = { a_baud, e_tx, e_low, e_enable };

static void deliver(uint8_t byte, bool brk, bool error)
{
    for (unsigned i = 0u; i < NODES; i++) {
        if (Bus.node[i].awake) {
            lin_rx(Bus.node[i].lin, byte, brk, error, Bus.now);
        }
    }
}

/* break, wake-up pulse */
static void bus_low(void)
{
    bool low = Bus.node[ADAPTER].low || Bus.node[ECU].low;
    if (low && !Bus.low) {
        Bus.low_at = Bus.now;
        Bus.brk    = false;
    } else if (low && !Bus.brk && (Bus.now >= Bus.low_at + bits(BYTE_BITS))) {
        Bus.brk = true;                  /* no stop bit: the UART reports a break */
        deliver(0u, true, true);
    } else if (!low && Bus.low && !Bus.brk) {
        uint32_t n = (uint32_t)(Bus.now - Bus.low_at) / bits(1u);
        if (n > 0u) {                    /* a short pulse looks like a byte */
            deliver((uint8_t)(0xFFu << ((n > 9u) ? 8u : (n - 1u))), false, false);
        }
    } else {
        /* nothing has changed */
    }
    Bus.low = low;
}

static void bus_bytes(void)
{
    uint64_t end = 0u;                   /* of the first byte that is on the wire, 0 = none */
    for (unsigned i = 0u; i < NODES; i++) {
        node_t *n = &Bus.node[i];
        if (!n->sending && (n->n > 0u)) {
            n->sending = true;
            n->start   = Bus.now;
        }
        if (n->sending && ((end == 0u) || (n->start + bits(BYTE_BITS) < end))) {
            end = n->start + bits(BYTE_BITS);
        }
    }
    if ((end == 0u) || (Bus.now < end)) {
        return;
    }
    uint8_t  byte  = 0xFFu;
    bool     error = false;
    uint64_t first = end - bits(BYTE_BITS);
    for (unsigned i = 0u; i < NODES; i++) {
        node_t *n = &Bus.node[i];
        if (n->sending) {                /* both: a 0 wins; not at the same time: rubbish */
            byte &= n->fifo[0];
            error = error || (n->start > first + bits(1u) / 2u);
            n->sending = false;
            n->n--;
            memmove(&n->fifo[0], &n->fifo[1], n->n);
        }
    }
    if (!Bus.low) {
        deliver(byte, false, error);
    }
}

/* ------------------------------ the ECUs ------------------------------ */
static struct {
    uint64_t opened;                     /* Adapter.t0 this node was started for, 0 = off */
    uint64_t next;
    uint32_t count;
    uint8_t  drv, pass;                  /* buckles as heard on the bus */
} Sim;

static const uint8_t Ids[] = { LAMP, CHIME, CALIB, SEAT_DRV, SEAT_PASS, KEYS };
static const uint8_t Len[] = { 2u, 1u, 1u, 2u, 4u, 1u };

static void ecu_open(const lin_t *a)
{
    bool srs = (a->role != LIN_MASTER);
    (void)lin_open(&Ecu, a->baud, srs ? LIN_MASTER : LIN_SLAVE, Bus.now);
    for (unsigned i = 0u; i < sizeof(Ids); i++) {
        (void)lin_declare(&Ecu, Ids[i], Len[i], true);
    }
    if (srs) {                           /* the table Normal of SafeCar_LIN.ldf */
        static const lin_slot_t normal[] = {
            { 10000u, false, 1u, { LAMP } }, { 10000u, false, 1u, { SEAT_DRV } }, { 10000u, false, 1u, { SEAT_PASS } },
            { 10000u, true, 2u, { CHIME, CALIB } }, { 10000u, false, 1u, { KEYS } } };
        for (unsigned i = 0u; i < sizeof(normal) / sizeof(normal[0]); i++) {
            lin_slot_t s = normal[i];
            if (a->baud < 19200u) {
                s.us = s.us * 19200u / a->baud;
            }
            (void)lin_add_slot(&Ecu, 1u, &s);
        }
        (void)lin_run(&Ecu, 1u, Bus.now);
    }
    Sim.opened = a->t0;
    Sim.next   = Bus.now;
    Sim.count  = 0u;
    Sim.drv    = Sim.pass = UNKNOWN;
}

static uint8_t lamp(uint8_t buckle)      { return (buckle == LATCHED) ? 0u : (buckle == OPEN) ? 1u : 2u; }

/* up and down between 0 and top */
static uint32_t triangle(uint32_t n, uint32_t top)
{
    n %= 2u * top;
    return (n < top) ? n : (2u * top - n);
}

/* Bits that belong to no signal are 1 */
static void ecu_data(uint8_t id, uint8_t *d)
{
    uint32_t n      = Sim.count;
    uint8_t  buckle = ((n % 150u) >= 120u) ? OPEN : LATCHED;     /* the passenger: 12 s latched, 3 s open */
    uint32_t weight = 300u + triangle(n, 100u);                  /* 60 to 80 kg, 0.2 kg per bit */
    switch (id) {
    case LAMP:
        d[0] = (uint8_t)(lamp(Sim.drv) | (lamp(Sim.pass) << 2) | (8u << 4));
        d[1] = (uint8_t)(0xF0u | (n & 0x0Fu));                   /* alive counter */
        break;
    case CHIME:     d[0] = 0xFDu; break;
    case CALIB:     d[0] = 0x00u; break;
    case SEAT_DRV:  d[0] = 0x7Cu | LATCHED; d[1] = (uint8_t)(100u + triangle(n / 5u, 50u)); break;   /* 100 to 150 mm */
    case SEAT_PASS:
        d[0] = (uint8_t)(0x60u | (3u << 2) | buckle);            /* adult */
        d[1] = (uint8_t)weight;
        d[2] = (uint8_t)(0xFCu | (weight >> 8));
        d[3] = 0xFFu;
        break;
    default:        d[0] = 0xF8u; break;
    }
}

static void ecu_step(const lin_t *a)
{
    if (!a->open) {
        if (Sim.opened != 0u) {
            lin_close(&Ecu);
            Sim.opened = 0u;
        }
        return;
    }
    if (Sim.opened != a->t0) {
        ecu_open(a);
    }
    lin_event_t e;
    uint32_t    lost;
    while (lin_event(&Ecu, &e, &lost)) {
        if ((e.type != LIN_EV_RX) || (e.result != LIN_RES_OK)) {
            continue;
        }
        if (e.id == SEAT_DRV) {
            Sim.drv = e.data[0] & 3u;
        } else if (e.id == SEAT_PASS) {
            uint8_t now = e.data[0] & 3u;
            if ((now == OPEN) && (Sim.pass == LATCHED)) {
                (void)lin_once(&Ecu, CHIME);                     /* only SRS has a slot for it */
            }
            Sim.pass = now;
        } else {
            /* not of interest */
        }
    }
    bool change = (Bus.now >= Sim.next);
    if (change) {
        Sim.next = Bus.now + CHANGE_US;
        Sim.count++;
    }
    for (unsigned i = 0u; i < sizeof(Ids); i++) {
        uint8_t id = Ids[i];
        if (a->frame[id].pub) {
            (void)lin_unpublish(&Ecu, id);                       /* the PC plays this node */
        } else if (change || !Ecu.frame[id].pub) {
            uint8_t d[8];
            ecu_data(id, d);
            (void)lin_publish(&Ecu, id, d, Len[i]);
        } else {
            /* stays as it is */
        }
    }
}

void sim_init(lin_t *adapter)
{
    memset(&Bus, 0, sizeof(Bus));
    memset(&Sim, 0, sizeof(Sim));
    Bus.baud              = 19200u;
    Bus.node[ADAPTER].lin = adapter;
    Bus.node[ECU].lin     = &Ecu;
    lin_init(&Ecu, &Ecu_Port, NULL);
}

void sim_step(uint64_t now)
{
    Bus.now = now;
    ecu_step(Bus.node[ADAPTER].lin);
    bus_low();
    bus_bytes();
    lin_step(Bus.node[ADAPTER].lin, now);
    lin_step(&Ecu, now);
}
