/* vm.c - see vm.h */
#include "io.h"
#include <math.h>
#include <stddef.h>
#include <string.h>

#define NONE    ((double)NAN)

static void guard(const io_t *io, bool on)
{
    if (io->port->guard != NULL) {
        io->port->guard(on);
    }
}

static uint64_t clock_now(const io_t *io) { return (io->port->clock != NULL) ? io->port->clock() : io->soft_now; }

/* ------------------------------ what waits ------------------------------ */
/* frame: or NULL. The caller keeps interrupts away */
static void push(io_t *io, uint16_t entry, double arg, uint64_t ts, const vm_frame_t *frame)
{
    vm_t *m = &io->vm;
    if (m->q_in - m->q_out >= VM_QUEUE) {
        m->missed = true;
        return;
    }
    m->queue[m->q_in % VM_QUEUE].entry = entry;
    m->queue[m->q_in % VM_QUEUE].arg   = arg;
    m->queue[m->q_in % VM_QUEUE].ts    = ts;
    if (frame != NULL) {
        m->queue[m->q_in % VM_QUEUE].id  = frame->id;
        m->queue[m->q_in % VM_QUEUE].len = frame->len;
        memcpy(m->queue[m->q_in % VM_QUEUE].data, frame->data, 8u);
    }
    __asm__ volatile("" ::: "memory");
    m->q_in++;
    if (io->port->kick != NULL) {
        io->port->kick();
    }
}

void vm_edge(io_t *io, uint8_t pin, double value, uint64_t ts)
{
    vm_t *m = &io->vm;
    for (uint32_t i = 0u; m->on && (i < m->hooks); i++) {
        if (m->hook[i].pin == pin) {
            push(io, m->hook[i].entry, value, ts, NULL);
        }
    }
}

void vm_timers(io_t *io, uint64_t now, uint64_t *next)
{
    vm_t *m = &io->vm;
    for (uint32_t i = 0u; m->on && (i < VM_TIMERS); i++) {
        if (!m->timer[i].on) {
            continue;
        }
        if (now >= m->timer[i].due) {
            push(io, m->timer[i].entry, NONE, m->timer[i].due, NULL);
            if (m->timer[i].period == 0u) {
                m->timer[i].on = false;
                continue;
            }
            m->timer[i].due += m->timer[i].period;
            if (m->timer[i].due <= now) {
                m->timer[i].due = now + m->timer[i].period;      /* far behind: no hurry to catch up */
            }
        }
        if (m->timer[i].due < *next) {
            *next = m->timer[i].due;
        }
    }
}

/* what has come over LIN. Frames of our own start nothing */
static void listen(io_t *io, bool quiet)
{
    vm_t      *m = &io->vm;
    vm_frame_t f;
    while ((io->heard != NULL) && io->heard(io->bus, &f)) {
        f.id &= VM_IDS - 1u;
        f.len = (f.len > 8u) ? 8u : f.len;
        m->last[f.id].len = f.len;
        memcpy(m->last[f.id].data, f.data, 8u);
        for (uint32_t i = 0u; !quiet && !f.own && (i < m->hooks); i++) {
            if (m->hook[i].pin == VM_LIN + f.id) {
                guard(io, true);         /* edges and timers use the same queue */
                push(io, m->hook[i].entry, NONE, f.ts, &f);
                guard(io, false);
            }
        }
    }
}

void vm_off(io_t *io)
{
    vm_t *m = &io->vm;
    guard(io, true);
    m->on     = false;
    m->q_out  = m->q_in;
    m->s_out  = m->s_in;
    m->hooks  = 0u;
    m->missed = false;
    m->mute   = false;
    memset(m->last, 0, sizeof(m->last));
    for (uint32_t i = 0u; i < VM_TIMERS; i++) {
        m->timer[i].on = false;
    }
    guard(io, false);
}

bool vm_go(io_t *io, uint32_t len, uint32_t globals)
{
    vm_t *m = &io->vm;
    if (m->on || (len > VM_CODE) || (globals > VM_GLOBALS)) {
        return false;
    }
    listen(io, true);                    /* old ones: no reason to answer them now */
    m->len     = len;
    m->globals = globals;
    m->next    = 0u;
    memcpy(m->said, m->g, sizeof(m->said));
    memset(m->told, 0, sizeof(m->told));
    m->on = true;
    return true;
}

bool vm_waits(const io_t *io) { return io->vm.on && (io->vm.q_in != io->vm.q_out); }

/* ------------------------------ what a handler can do ------------------------------ */
static void say(io_t *io, io_what_t what, uint16_t id, uint8_t n, const double *v)
{
    vm_t    *m  = &io->vm;
    uint32_t in = m->s_in, at = in % VM_SAYS;
    if (in - m->s_out >= VM_SAYS) {
        m->mute = true;
        return;
    }
    m->say[at].ts   = clock_now(io);
    m->say[at].what = (uint8_t)what;
    m->say[at].id   = id;
    m->say[at].n    = n;
    for (uint8_t i = 0u; i < n; i++) {
        m->say[at].v[i] = v[i];
    }
    __asm__ volatile("" ::: "memory");
    m->s_in = in + 1u;
}

static void complain(io_t *io, vm_error_t e, uint16_t line)
{
    double code = (double)e;
    say(io, IO_FAIL, line, 1u, &code);
}

static double pin_value(const io_t *io, uint32_t pin, bool invert)
{
    const io_pin_t *p = &io->pin[pin];
    switch (p->mode) {
    case IO_DI:  return (io->port->get((uint8_t)pin) != invert) ? 1.0 : 0.0;
    case IO_DO:  return ((p->value != 0u) != invert) ? 1.0 : 0.0;
    case IO_PWM: return (double)(invert ? (IO_DUTY_MAX - p->value) : p->value) / 100.0;
    case IO_AI:  return p->told ? (double)p->value : NONE;       /* mV */
    default:     return NONE;
    }
}

static bool pin_set(io_t *io, uint32_t pin, bool invert, double v)
{
    uint32_t raw;
    if (io->pin[pin].mode == IO_DO) {
        if ((v != 0.0) && (v != 1.0)) {
            return false;
        }
        raw = ((v != 0.0) != invert) ? 1u : 0u;
    } else if (io->pin[pin].mode == IO_PWM) {
        if (!((v >= 0.0) && (v <= 100.0))) {
            return false;
        }
        raw = (uint32_t)rint(v * 100.0);
        raw = invert ? (IO_DUTY_MAX - raw) : raw;
    } else {
        return false;
    }
    io_put_now(io, pin, raw);
    return true;
}

static bool whole(double v, int64_t *out)
{
    if (!(fabs(v) < 9007199254740992.0) || (v != trunc(v))) {
        return false;
    }
    *out = (int64_t)v;
    return true;
}

/* -> its handle, 0: not possible. Counted from the event, not from now: a chain of timers does not drift */
static double timer_set(io_t *io, uint16_t entry, double ms, bool repeat)
{
    vm_t *m = &io->vm;
    if (!((ms >= 0.0) && (ms <= 86400000.0))) {
        return 0.0;
    }
    uint64_t us = (uint64_t)rint(ms * 1000.0);
    if (repeat && (us < IO_PERIOD_MIN)) {
        us = IO_PERIOD_MIN;
    }
    double handle = 0.0;
    guard(io, true);                     /* io_run ends timers */
    for (uint32_t i = 0u; (i < VM_TIMERS) && (handle == 0.0); i++) {
        if (!m->timer[i].on) {
            m->timer[i].turn   = (m->timer[i].turn + 1u) % 1000000u;
            m->timer[i].entry  = entry;
            m->timer[i].due    = m->ts + us;
            m->timer[i].period = repeat ? us : 0u;
            m->timer[i].on     = true;
            handle = (double)(i + 1u + VM_TIMERS * m->timer[i].turn);
            io_run(io, clock_now(io));
        }
    }
    guard(io, false);
    return handle;
}

static void timer_off(io_t *io, double handle)
{
    if (!((handle >= 1.0) && (handle < 1e9))) {
        return;                          /* None, or something else that is not a timer */
    }
    uint32_t h = (uint32_t)handle - 1u, i = h % VM_TIMERS;
    if (io->vm.timer[i].turn == h / VM_TIMERS) {     /* not a later one in the same place */
        io->vm.timer[i].on = false;
    }
}

/* bits of a frame, the lowest one first */
static double field(const uint8_t *data, uint8_t from, uint8_t n, bool is_signed)
{
    uint64_t all;
    memcpy(&all, data, 8u);
    all >>= (from & 63u);
    uint64_t v = all & ((1ull << n) - 1u);
    return (is_signed && ((v >> (n - 1u)) != 0u)) ? ((double)v - ldexp(1.0, n)) : (double)v;
}

static bool field_put(uint8_t *data, uint8_t from, uint8_t n, double v)
{
    int64_t x;
    if (!whole(v, &x) || (v >= ldexp(1.0, n)) || (v < -ldexp(1.0, n - 1))) {
        return false;
    }
    uint64_t all, mask = ((1ull << n) - 1u) << (from & 63u);
    memcpy(&all, data, 8u);
    all = (all & ~mask) | (((uint64_t)x << (from & 63u)) & mask);
    memcpy(data, &all, 8u);
    return true;
}

/* ------------------------------ one handler ------------------------------ */
static bool is_false(double v) { return (v == 0.0) || isnan(v); }

/* a // b or a % b, to the last bit as Python does it: the rest has the sign of b */
static double divided(double a, double b, bool want_rest)
{
    double rest = fmod(a, b), times = (a - rest) / b;
    if ((rest != 0.0) && ((b < 0.0) != (rest < 0.0))) {
        rest   += b;
        times -= 1.0;
    }
    return want_rest ? rest : rint(times);
}

static bool same(double a, double b) { return (a == b) || (isnan(a) && isnan(b)); }

#define NEED(n)     do { if (sp < (n)) { return VM_BAD; } } while (0)
#define ROOM()      do { if (sp >= VM_STACK) { return VM_DEEP; } } while (0)
#define ONE(expr)   do { NEED(1u); a = s[sp - 1u]; if (isnan(a)) { return VM_NONE; } s[sp - 1u] = (expr); } while (0)
#define PAIR()      do { NEED(2u); b = s[--sp]; a = s[sp - 1u]; } while (0)
#define TWO(expr)   do { PAIR(); if (isnan(a) || isnan(b)) { return VM_NONE; } s[sp - 1u] = (expr); } while (0)
#define RATIO(expr) do { PAIR(); if (isnan(a) || isnan(b)) { return VM_NONE; } if (b == 0.0) { return VM_ZERO; } s[sp - 1u] = (expr); } while (0)

static vm_error_t handler(io_t *io, uint32_t pc, double arg, uint16_t *line)
{
    vm_t    *m = &io->vm;
    double  *s = m->stack, a, b;
    uint32_t sp = 0u, base = 0u, top = 0u, depth = 0u;
    int64_t  x, y;
    struct { uint32_t pc, base, top; } frame[VM_FRAMES];
    m->local[0] = arg;
    for (uint32_t used = 0u; used < VM_BUDGET; used++) {
        if ((pc >= m->len) || (pc + 11u > VM_CODE)) {            /* the longest instruction has 11 bytes */
            return VM_BAD;
        }
        const uint8_t *c = &m->code[pc];
        uint32_t       w = c[1] | ((uint32_t)c[2] << 8);         /* the operand, when it has 16 bits */
        pc++;
        switch ((vm_op_t)c[0]) {
        case OP_END:   return VM_OK;
        case OP_NUM:   ROOM(); memcpy(&s[sp++], &c[1], 8u); pc += 8u; break;
        case OP_GLD:   ROOM(); if (c[1] >= m->globals) { return VM_BAD; } s[sp++] = m->g[c[1]]; pc++; break;
        case OP_GST:   NEED(1u); if (c[1] >= m->globals) { return VM_BAD; } m->g[c[1]] = s[--sp]; pc++; break;
        case OP_LLD:   ROOM(); if (base + c[1] >= VM_LOCALS) { return VM_DEEP; } s[sp++] = m->local[base + c[1]]; pc++; break;
        case OP_LST:   NEED(1u); if (base + c[1] >= VM_LOCALS) { return VM_DEEP; } m->local[base + c[1]] = s[--sp]; pc++; break;
        case OP_POP:   NEED(1u); sp--; break;
        case OP_LINE:  *line = (uint16_t)w; pc += 2u; break;
        case OP_ENTER:                                           /* number of arguments, of all locals */
            top = base + c[2];
            if (top > VM_LOCALS) { return VM_DEEP; }
            for (uint32_t i = base + c[1]; i < top; i++) { m->local[i] = NONE; }
            pc += 2u;
            break;
        case OP_CALL:                                            /* where, number of arguments */
            NEED(c[3]);
            if ((depth == VM_FRAMES) || (top + c[3] > VM_LOCALS)) { return VM_DEEP; }
            frame[depth].pc = pc + 3u; frame[depth].base = base; frame[depth].top = top;
            depth++;
            sp -= c[3];
            memcpy(&m->local[top], &s[sp], c[3] * sizeof(double));
            base = top;
            pc   = w;
            break;
        case OP_RET:
            NEED(1u);
            if (depth == 0u) { return VM_OK; }
            depth--;
            pc = frame[depth].pc; base = frame[depth].base; top = frame[depth].top;
            break;
        case OP_JMP:   pc = w; break;
        case OP_JZ:    NEED(1u); pc = is_false(s[--sp]) ? w : (pc + 2u); break;
        case OP_JZK:   NEED(1u); if (is_false(s[sp - 1u])) { pc = w; } else { sp--; pc += 2u; } break;      /* `and` */
        case OP_JNZK:  NEED(1u); if (!is_false(s[sp - 1u])) { pc = w; } else { sp--; pc += 2u; } break;     /* `or` */
        case OP_ADD:   TWO(a + b); break;
        case OP_SUB:   TWO(a - b); break;
        case OP_MUL:   TWO(a * b); break;
        case OP_DIV:   RATIO(a / b); break;
        case OP_FDIV:  RATIO(divided(a, b, false)); break;
        case OP_MOD:   RATIO(divided(a, b, true)); break;
        case OP_NEG:   ONE(-a); break;
        case OP_NOT:   NEED(1u); s[sp - 1u] = is_false(s[sp - 1u]) ? 1.0 : 0.0; break;
        case OP_ABS:   ONE(fabs(a)); break;
        case OP_MIN:   TWO((b < a) ? b : a); break;
        case OP_MAX:   TWO((b > a) ? b : a); break;
        case OP_INT:   ONE(trunc(a)); break;
        case OP_ROUND: ONE(rint(a)); break;                      /* half to even, as Python */
        case OP_AND: case OP_OR: case OP_XOR: case OP_SHL: case OP_SHR:
            PAIR();
            if (!whole(a, &x) || !whole(b, &y)) { return VM_BITS; }
            if ((c[0] >= (uint8_t)OP_SHL) && ((y < 0) || (y > 52))) { return VM_BITS; }
            s[sp - 1u] = (c[0] == (uint8_t)OP_AND) ? (double)(x & y) : (c[0] == (uint8_t)OP_OR) ? (double)(x | y)
                       : (c[0] == (uint8_t)OP_XOR) ? (double)(x ^ y) : (c[0] == (uint8_t)OP_SHL) ? ldexp(a, (int)y)
                       : floor(ldexp(a, -(int)y));
            break;
        case OP_INV:   NEED(1u); if (!whole(s[sp - 1u], &x)) { return VM_BITS; } s[sp - 1u] = (double)~x; break;
        case OP_LT:    TWO((a < b) ? 1.0 : 0.0); break;
        case OP_LE:    TWO((a <= b) ? 1.0 : 0.0); break;
        case OP_EQ:    PAIR(); s[sp - 1u] = same(a, b) ? 1.0 : 0.0; break;
        case OP_NE:    PAIR(); s[sp - 1u] = same(a, b) ? 0.0 : 1.0; break;
        case OP_GT:    TWO((a > b) ? 1.0 : 0.0); break;
        case OP_GE:    TWO((a >= b) ? 1.0 : 0.0); break;
        case OP_PIN:   ROOM(); if (c[1] >= IO_PINS) { return VM_BAD; } s[sp++] = pin_value(io, c[1], c[2] != 0u); pc += 2u; break;
        case OP_SET:
            NEED(1u);
            if (c[1] >= IO_PINS) { return VM_BAD; }
            if (!pin_set(io, c[1], c[2] != 0u, s[--sp])) { complain(io, VM_PIN, *line); }     /* and go on, as on the PC */
            pc += 2u;
            break;
        case OP_NOW:   ROOM(); s[sp++] = (double)clock_now(io) / 1e6 - m->g[0]; break;
        case OP_TIMER:                                           /* ms, repeat -> handle */
            PAIR();
            s[sp - 1u] = timer_set(io, (uint16_t)w, a, !is_false(b));
            if (s[sp - 1u] == 0.0) { return VM_TIMER; }
            pc += 2u;
            break;
        case OP_CANCEL: NEED(1u); timer_off(io, s[--sp]); break;
        case OP_SAY:                                             /* which message, number of values */
            if (c[3] > VM_VALUES) { return VM_BAD; }
            NEED(c[3]);
            sp -= c[3];
            say(io, IO_SAY, (uint16_t)w, c[3], &s[sp]);
            pc += 3u;
            break;
        case OP_BYTE:                                            /* index -> byte of the frame; -1 is the last one */
            NEED(1u);
            if (!whole(s[sp - 1u], &x)) { return VM_INDEX; }
            x += (x < 0) ? m->len8 : 0;
            if ((x < 0) || (x >= m->len8)) { return VM_INDEX; }
            s[sp - 1u] = m->data[x];
            break;
        case OP_MSG:                                             /* 0: ID, 1: length, 2: time */
            ROOM();
            s[sp++] = (c[1] == 0u) ? (double)m->id : (c[1] == 1u) ? (double)m->len8 : ((double)m->ts / 1e6 - m->g[0]);
            pc++;
            break;
        case OP_SIG: {                                           /* ID or 255: this frame, first bit, number of bits + 128 if signed */
            uint8_t n = c[3] & 127u;
            ROOM();
            if ((n == 0u) || (n > 52u) || ((c[1] != 255u) && (c[1] >= VM_IDS))) { return VM_BAD; }
            s[sp++] = (c[1] == 255u) ? field(m->data, c[2], n, c[3] > 127u)
                    : (m->last[c[1]].len == 0u) ? NONE : field(m->last[c[1]].data, c[2], n, c[3] > 127u);
            pc += 3u;
            break;
        }
        case OP_FRAME:                                           /* ID, length, 8 bytes to begin with */
            if ((c[1] >= VM_IDS) || (c[2] == 0u) || (c[2] > 8u)) { return VM_BAD; }
            m->out_id  = c[1];
            m->out_len = c[2];
            memcpy(m->out, &c[3], 8u);
            pc += 10u;
            break;
        case OP_PUT:                                             /* first bit, number of bits */
            NEED(1u);
            if ((c[2] == 0u) || (c[2] > 52u)) { return VM_BAD; }
            if (!field_put(m->out, c[1], c[2], s[--sp])) { return VM_BITS; }
            pc += 2u;
            break;
        case OP_SEND: {                                          /* who sends it, for the PC */
            int done = (io->publish != NULL) ? io->publish(io->bus, m->out_id, m->out, m->out_len) : 0;
            ROOM();
            s[sp++] = (done != 0) ? 1.0 : 0.0;                   /* send() is TRUE or FALSE */
            if (done == 0) { complain(io, VM_SEND, *line); }
            if (done == 2) {
                double raw;
                memcpy(&raw, m->out, 8u);
                say(io, IO_PUB, (uint16_t)(m->out_id | ((uint16_t)c[1] << 8)), 1u, &raw);
            }
            pc++;
            break;
        }
        default:       return VM_BAD;
        }
    }
    return VM_LONG;
}

void vm_run(io_t *io, uint32_t most_us)
{
    vm_t    *m     = &io->vm;
    uint64_t begin = clock_now(io);
    if (m->on) {
        listen(io, false);
    }
    while (vm_waits(io)) {
        uint32_t at    = m->q_out % VM_QUEUE;
        uint16_t entry = m->queue[at].entry, line = 0u;
        double   arg   = m->queue[at].arg;
        m->ts   = m->queue[at].ts;
        m->id   = m->queue[at].id;
        m->len8 = m->queue[at].len;
        memcpy(m->data, m->queue[at].data, 8u);
        __asm__ volatile("" ::: "memory");
        m->q_out++;
        vm_error_t e = handler(io, entry, arg, &line);
        if (e != VM_OK) {
            complain(io, e, line);
        }
        if ((most_us != 0u) && (clock_now(io) - begin >= most_us)) {
            break;
        }
    }
}
