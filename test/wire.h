/* wire.h - a LIN bus bit by bit: any number of nodes, each with a UART like that of the chip. For the tests. */
#ifndef WIRE_H
#define WIRE_H

#include "lin.h"

#define WIRE_TICK 4u                     /* us; a bit at 19200 is 13 ticks */

typedef struct {
    /* sender */
    double  bit_us;
    uint8_t fifo[16];
    int     fifo_n;
    bool    sending;
    double  tx_start;
    uint16_t shift;                      /* start, 8 data, stop */
    bool    low;
    bool    connected;                   /* wired, and 12 V there */
    bool    awake;                       /* SLP_N */
    /* receiver */
    bool    receiving, wait_high;
    double  rx_start;
    int     rx_bit;
    uint16_t rx_shift;
    double  low_since;
    lin_t  *lin;                         /* or NULL: a node of the test */
    /* what a node of the test has received */
    struct { uint8_t byte; bool brk; uint64_t at; } log[4096];
    int     logs;
} wire_node_t;

typedef struct { wire_node_t *node[4]; int nodes; uint64_t now; bool stuck_low; bool level; } wire_t;

extern const lin_port_t Wire_Port;       /* ctx: wire_node_t* */
void wire_add(wire_t *w, wire_node_t *n, lin_t *lin, uint32_t baud);
void wire_tick(wire_t *w);               /* one WIRE_TICK, and lin_step of every node */
void wire_send(wire_node_t *n, uint8_t byte);

#endif
