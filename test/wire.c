/* wire.c - see wire.h */
#include "wire.h"
#include <string.h>

static void set_baud(void *ctx, uint32_t baud) { ((wire_node_t *)ctx)->bit_us = 1e6 / baud; }
static void tx(void *ctx, uint8_t b)           { wire_send(ctx, b); }
static void low(void *ctx, bool on)            { ((wire_node_t *)ctx)->low = on; }
static void enable(void *ctx, bool on)         { ((wire_node_t *)ctx)->awake = on; }
const lin_port_t Wire_Port = { set_baud, tx, low, enable };

void wire_send(wire_node_t *n, uint8_t byte)
{
    if (n->fifo_n < 16) {
        n->fifo[n->fifo_n++] = byte;
    }
}

void wire_add(wire_t *w, wire_node_t *n, lin_t *lin, uint32_t baud)
{
    memset(n, 0, sizeof(*n));
    n->bit_us    = 1e6 / baud;
    n->connected = true;
    n->awake     = (lin == NULL);
    n->low_since = -1.0;
    n->lin       = lin;
    w->node[w->nodes++] = n;
    w->level = true;
}

static bool output(wire_node_t *n, double t)
{
    if (!n->sending && (n->fifo_n > 0)) {
        n->sending  = true;
        n->tx_start = t;
        n->shift    = (uint16_t)((n->fifo[0] << 1) | 0x200u);
        memmove(&n->fifo[0], &n->fifo[1], (size_t)--n->fifo_n);
    }
    bool level = true;
    if (n->sending) {
        int bit = (int)((t - n->tx_start) / n->bit_us);
        if (bit >= 10) {
            n->sending = false;
            return output(n, t);         /* the next byte follows without a gap */
        }
        level = ((n->shift >> bit) & 1u) != 0u;
    }
    return level && !n->low;
}

static void received(wire_node_t *n, uint8_t byte, bool brk, bool error, uint64_t now)
{
    if (n->lin != NULL) {
        lin_rx(n->lin, byte, brk, error, now);
    } else if (n->logs < 4096) {
        n->log[n->logs].byte = byte;
        n->log[n->logs].brk  = brk;
        n->log[n->logs++].at = now;
    }
}

static void input(wire_node_t *n, bool level, uint64_t now)
{
    double t = (double)now;
    if (n->wait_high) {                  /* after a break the UART waits for the line to go high */
        n->wait_high = !level;
        return;
    }
    if (!n->receiving) {
        if (!level) {
            n->receiving = true;
            n->rx_start  = t;
            n->rx_bit    = 0;
            n->rx_shift  = 0u;
        }
        return;
    }
    if (t >= n->rx_start + (n->rx_bit + 0.5) * n->bit_us) {
        n->rx_shift |= (uint16_t)((level ? 1u : 0u) << n->rx_bit);
        if (n->rx_bit == 0 && level) {   /* a spike, no start bit */
            n->receiving = false;
            return;
        }
        if (++n->rx_bit == 10) {
            uint8_t byte = (uint8_t)(n->rx_shift >> 1);
            bool    stop = (n->rx_shift & 0x200u) != 0u;
            n->receiving = false;
            n->wait_high = !level;
            received(n, byte, !stop && (byte == 0u), !stop, now);
        }
    }
}

void wire_tick(wire_t *w)
{
    w->now += WIRE_TICK;
    bool level = !w->stuck_low;
    for (int i = 0; i < w->nodes; i++) {
        if (w->node[i]->connected && w->node[i]->awake) {
            level = output(w->node[i], (double)w->now) && level;
        } else {
            (void)output(w->node[i], (double)w->now);
        }
    }
    w->level = level;
    for (int i = 0; i < w->nodes; i++) {
        input(w->node[i], (w->node[i]->connected && w->node[i]->awake) ? level : true, w->now);
        if (w->node[i]->lin != NULL) {
            lin_step(w->node[i]->lin, w->now);
        }
    }
}
