/* vm.h - runs what CANStudio has made of the handlers of a script (its canstudio/scripting/picocode.py knows the same numbers).
 *
 * A stack machine. Every number is a double; None is a NaN. A handler begins with a change of an input, a LIN frame or a timer,
 * and runs to its end: below the interrupts of the pins and above the main loop. All that comes from outside is checked while it runs. */
#ifndef VM_H
#define VM_H

#include <stdbool.h>
#include <stdint.h>

#define VM_CODE         16384u
#define VM_GLOBALS      128u             /* number 0: seconds between the clock of the Pico and that of the measurement */
#define VM_HOOKS        64u
#define VM_TIMERS       16u
#define VM_QUEUE        64u              /* handlers that wait */
#define VM_SAYS         128u
#define VM_VALUES       6u               /* of one message */
#define VM_STACK        32u
#define VM_LOCALS       256u
#define VM_FRAMES       12u
#define VM_LIN          64u              /* HOOK: 64 + ID of a LIN frame, instead of a pin */
#define VM_IDS          64u
#define VM_BUDGET       20000u           /* instructions of one handler: a loop without end must not stop the Pico */

typedef enum {
    OP_END, OP_NUM, OP_GLD, OP_GST, OP_LLD, OP_LST, OP_POP, OP_LINE, OP_ENTER, OP_CALL, OP_RET,                     /* 0 */
    OP_JMP, OP_JZ, OP_JZK, OP_JNZK,                                                                                /* 11 */
    OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_FDIV, OP_MOD, OP_NEG, OP_NOT, OP_ABS, OP_MIN, OP_MAX, OP_INT, OP_ROUND,      /* 15 */
    OP_AND, OP_OR, OP_XOR, OP_SHL, OP_SHR, OP_INV,                                                                 /* 28 */
    OP_LT, OP_LE, OP_EQ, OP_NE, OP_GT, OP_GE,                                                                      /* 34 */
    OP_PIN, OP_SET, OP_NOW, OP_TIMER, OP_CANCEL, OP_SAY,                                                           /* 40 */
    OP_BYTE, OP_MSG, OP_SIG, OP_FRAME, OP_PUT, OP_SEND                                                             /* 46: LIN */
} vm_op_t;

/* MISSED and MUTE: changes or messages came faster than they could be worked off */
typedef enum { VM_OK, VM_ZERO, VM_PIN, VM_LONG, VM_DEEP, VM_BITS, VM_TIMER, VM_BAD, VM_NONE, VM_MISSED, VM_MUTE, VM_SEND, VM_INDEX } vm_error_t;

typedef struct { uint64_t ts; uint8_t id, len; bool own; uint8_t data[8]; } vm_frame_t;

typedef struct {
    uint8_t  code[VM_CODE];
    uint32_t len;
    double   g[VM_GLOBALS], said[VM_GLOBALS];
    uint64_t told[VM_GLOBALS];
    uint32_t globals, next;
    struct { uint8_t pin; uint16_t entry; } hook[VM_HOOKS];
    uint32_t hooks;
    struct { bool on; uint16_t entry; uint32_t turn; uint64_t due, period; } timer[VM_TIMERS];
    struct { uint64_t ts; double arg; uint16_t entry; uint8_t id, len, data[8]; } queue[VM_QUEUE];
    volatile uint32_t q_in, q_out;
    struct { uint64_t ts; double v[VM_VALUES]; uint16_t id; uint8_t what, n; } say[VM_SAYS];
    volatile uint32_t s_in, s_out;
    volatile bool on, missed, mute;
    uint64_t ts;                         /* the event that the running handler answers */
    /* LIN */
    uint8_t  id, len8, data[8];          /* the frame that the running handler answers */
    struct { uint8_t len, data[8]; } last[VM_IDS];               /* len 0: not seen yet */
    uint8_t  out_id, out_len, out[8];    /* the frame that it puts together */
    double   stack[VM_STACK], local[VM_LOCALS];
} vm_t;

struct io_s;
void vm_off(struct io_s *io);
bool vm_go(struct io_s *io, uint32_t len, uint32_t globals);
void vm_edge(struct io_s *io, uint8_t pin, double value, uint64_t ts);       /* an input has changed; guarded or from an interrupt */
void vm_timers(struct io_s *io, uint64_t now, uint64_t *next);               /* from io_run */
void vm_run(struct io_s *io, uint32_t most_us);                              /* what waits, for so long; 0: all */
bool vm_waits(const struct io_s *io);

#endif
