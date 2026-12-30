/* io.c - see io.h */
#include "io.h"
#include <string.h>

/* LIN has GP4 to GP6, the Wi-Fi chip GP23 to GP25 and GP29 */
static bool usable(uint32_t pin)
{
    return (pin <= 3u) || ((pin >= 7u) && (pin <= 22u)) || ((pin >= 26u) && (pin <= 28u)) || (pin == IO_TEMP);
}

static bool analog(uint32_t pin) { return ((pin >= 26u) && (pin <= 28u)) || (pin == IO_TEMP); }

/* two pins of one slice have one frequency; GP(n) and GP(n+16) are even the same output */
static bool pwm_taken(const io_t *io, uint32_t pin, uint32_t hz)
{
    for (uint32_t i = 0u; i < IO_PINS; i++) {
        const io_pin_t *p = &io->pin[i];
        if ((i != pin) && (p->mode == IO_PWM) && (((i >> 1) & 7u) == ((pin >> 1) & 7u)) &&
            ((p->arg != hz) || ((i & 1u) == (pin & 1u)))) {
            return true;
        }
    }
    return false;
}

void io_pwm_calc(uint32_t clock, uint32_t hz, uint32_t *div16, uint32_t *top)
{
    uint64_t total = ((uint64_t)clock * 16u + hz / 2u) / hz;         /* clocks of one period, times 16 */
    uint64_t d     = (total + 65535u) / 65536u;                      /* the finest steps that fit into 16 bits */
    d = (d < 16u) ? 16u : (d > 4095u) ? 4095u : d;
    uint64_t n = (total + d / 2u) / d;
    *div16 = (uint32_t)d;
    *top   = (uint32_t)((n > 65535u) ? 65534u : n - 1u);             /* 65534: a level of 65535 is 100 % */
}

static void guard(const io_t *io, bool on)
{
    if (io->port->guard != NULL) {
        io->port->guard(on);
    }
}

/* the pin gets another use */
static void jobs_without(io_t *io, uint32_t pin)
{
    guard(io, true);
    for (uint32_t i = 0u; i < IO_JOBS; i++) {
        io_job_t *j = &io->job[i];
        bool uses = (j->trigger != JOB_START) && (j->pin == pin);
        for (uint32_t k = 0u; k < j->n; k++) {
            uses = uses || (j->step[k].pin == pin);
        }
        if (uses) {
            j->state = JOB_OFF;
            j->n     = 0u;
        }
    }
    guard(io, false);
}

io_ret_t io_setup(io_t *io, uint32_t pin, io_mode_t mode, uint32_t safe, uint32_t arg, uint64_t now)
{
    bool ok = usable(pin);
    switch (mode) {
    case IO_DI:  ok = ok && (pin != IO_TEMP) && (arg <= 1u);                                             break;
    case IO_DO:  ok = ok && (pin != IO_TEMP) && (safe <= 1u);                                            break;
    case IO_PWM: ok = ok && (pin != IO_TEMP) && (safe <= IO_DUTY_MAX) && (arg >= IO_HZ_MIN) && (arg <= IO_HZ_MAX); break;
    case IO_AI:  ok = ok && analog(pin) && (arg >= 1u) && (arg <= IO_AI_MS_MAX);                         break;
    default:     break;
    }
    if (!ok) {
        return IO_ERR_RANGE;
    }
    if ((mode == IO_PWM) && pwm_taken(io, pin, arg)) {
        return IO_ERR_BUSY;
    }
    io_pin_t *p = &io->pin[pin];
    uint8_t   n = (uint8_t)pin;
    if ((mode == IO_OFF) && (p->mode == IO_OFF)) {
        return IO_OK;
    }
    jobs_without(io, pin);
    vm_off(io);                          /* it was made for other pins */
    *p = (io_pin_t){ .mode = (uint8_t)mode, .safe = safe, .value = safe, .said = safe, .arg = arg, .at = now, .credit = IO_BURST, .credit_at = now };
    switch (mode) {
    case IO_DI:
        io->port->in(n, arg != 0u);
        p->at    = 0u;
        p->level = io->port->get(n);
        break;
    case IO_DO:  io->port->out(n, safe != 0u);                      break;
    case IO_PWM: io->port->pwm(n, arg, safe);                       break;
    case IO_AI:  io->port->analog(n); p->arg = arg * 1000u;         break;
    default:     io->port->off(n);                                  break;
    }
    if (mode != IO_OFF) {
        io->on = true;
    }
    return IO_OK;
}

static void put(io_t *io, uint32_t pin, uint32_t value)
{
    io_pin_t *p = &io->pin[pin];
    p->value = value;
    if (p->mode == IO_DO) {
        io->port->put((uint8_t)pin, value != 0u);
    } else {
        io->port->duty((uint8_t)pin, p->arg, value);
    }
}

io_ret_t io_set(io_t *io, uint32_t pin, uint32_t value)
{
    if (!io->on) {
        return IO_ERR_STATE;
    }
    if ((pin >= IO_PINS) || ((io->pin[pin].mode != IO_DO) && (io->pin[pin].mode != IO_PWM))) {
        return IO_ERR_UNKNOWN;
    }
    if (value > ((io->pin[pin].mode == IO_DO) ? 1u : IO_DUTY_MAX)) {
        return IO_ERR_RANGE;
    }
    guard(io, true);                     /* a job may use the same pin, or the other half of its timer */
    put(io, pin, value);
    io->pin[pin].said = value;
    guard(io, false);
    return IO_OK;
}

/* a fast signal must not fill the way to the PC */
static bool credit(io_pin_t *p, uint64_t ts)
{
    if (ts > p->credit_at) {
        uint64_t more = (ts - p->credit_at) / IO_EDGE_US;
        p->credit_at += more * IO_EDGE_US;
        p->credit     = (more >= IO_BURST - p->credit) ? IO_BURST : (p->credit + (uint32_t)more);
    }
    if (p->credit == 0u) {
        return false;
    }
    p->credit--;
    return true;
}

/* ------------------------------ jobs ------------------------------ */
/* All from here to io_run is short and is called by interrupts that do not interrupt each other, or guarded */
static void note(io_t *io, io_what_t what, uint8_t pin, uint32_t value, uint64_t ts)
{
    uint32_t in = io->log_in;
    if (in - io->log_out < IO_LOG) {     /* full: the last value is reported all the same, see io_event */
        io->log[in % IO_LOG].ts    = ts;
        io->log[in % IO_LOG].value = value;
        io->log[in % IO_LOG].pin   = pin;
        io->log[in % IO_LOG].what  = (uint8_t)what;
        __asm__ volatile("" ::: "memory");
        io->log_in = in + 1u;
    }
}

static uint64_t clock_now(const io_t *io, uint64_t now) { return (io->port->clock != NULL) ? io->port->clock() : now; }

static void job_end(io_t *io, uint32_t n, uint64_t now)
{
    io_job_t *j = &io->job[n];
    j->done++;
    j->next = 0u;
    if ((j->times != 0u) && (j->done >= j->times)) {
        j->state = JOB_OFF;
        note(io, IO_DONE, (uint8_t)n, j->done, now);
    } else if (j->trigger != JOB_START) {
        j->state = JOB_READY;
    } else {
        j->t0 += j->period;
        if (j->t0 + j->period < now) {
            j->t0 = now;                 /* far behind: no hurry to catch up */
        }
    }
}

void io_run(io_t *io, uint64_t now)
{
    uint64_t next = IO_NEVER;
    for (uint32_t n = 0u; n < IO_JOBS; n++) {
        io_job_t *j = &io->job[n];
        for (uint32_t k = 0u; (k <= 2u * IO_STEPS) && (j->state == JOB_RUNS); k++) {
            const io_step_t *s = &j->step[j->next];
            now = clock_now(io, now);
            if (now < j->t0 + s->after) {
                break;
            }
            put(io, s->pin, s->value);
            note(io, IO_OUT, s->pin, s->value, clock_now(io, now));
            if (++j->next == j->n) {
                job_end(io, n, now);
            }
        }
        if ((j->state == JOB_RUNS) && (j->t0 + j->step[j->next].after < next)) {
            next = j->t0 + j->step[j->next].after;
        }
    }
    vm_timers(io, clock_now(io, now), &next);
    if (io->port->wake != NULL) {
        io->port->wake(next);
    }
}

void io_put_now(io_t *io, uint32_t pin, uint32_t value)
{
    guard(io, true);
    put(io, pin, value);
    note(io, IO_OUT, (uint8_t)pin, value, clock_now(io, io->soft_now));
    guard(io, false);
}

void io_edge(io_t *io, uint8_t pin, bool level, uint64_t ts)
{
    bool any = false;
    for (uint32_t n = 0u; n < IO_JOBS; n++) {
        io_job_t *j = &io->job[n];       /* one that still runs does not begin again */
        if ((j->state == JOB_READY) && (j->pin == pin) && (j->trigger == (level ? JOB_RISE : JOB_FALL))) {
            j->t0    = ts;
            j->next  = 0u;
            j->state = JOB_RUNS;
            any      = true;
        }
    }
    if (any) {
        io_run(io, ts);
    }
    vm_edge(io, pin, level ? 1.0 : 0.0, ts);
}

io_ret_t io_job_off(io_t *io, uint32_t n)
{
    if (n >= IO_JOBS) {
        return IO_ERR_RANGE;
    }
    guard(io, true);
    io->job[n].state = JOB_OFF;
    io->job[n].n     = 0u;
    guard(io, false);
    return IO_OK;
}

io_ret_t io_job(io_t *io, uint32_t n, job_trigger_t trigger, uint32_t pin, uint32_t times, uint32_t period)
{
    if (!io->on) {
        return IO_ERR_STATE;
    }
    if ((n >= IO_JOBS) || (period > IO_US_MAX) || ((trigger == JOB_START) && (times != 1u) && (period < IO_PERIOD_MIN))) {
        return IO_ERR_RANGE;
    }
    if ((trigger != JOB_START) && ((pin >= IO_PINS) || (io->pin[pin].mode != IO_DI))) {
        return IO_ERR_UNKNOWN;
    }
    (void)io_job_off(io, n);
    io_job_t *j = &io->job[n];
    j->trigger = (uint8_t)trigger;
    j->pin     = (uint8_t)pin;
    j->times   = times;
    j->period  = period;
    j->done    = 0u;
    j->next    = 0u;
    j->state   = JOB_SETUP;
    return IO_OK;
}

io_ret_t io_step(io_t *io, uint32_t n, uint32_t after, uint32_t pin, uint32_t value)
{
    if (n >= IO_JOBS) {
        return IO_ERR_RANGE;
    }
    io_job_t *j = &io->job[n];
    if (!io->on || (j->state != JOB_SETUP)) {
        return IO_ERR_STATE;
    }
    if ((pin >= IO_PINS) || ((io->pin[pin].mode != IO_DO) && (io->pin[pin].mode != IO_PWM))) {
        return IO_ERR_UNKNOWN;
    }
    if ((value > ((io->pin[pin].mode == IO_DO) ? 1u : IO_DUTY_MAX)) || (after > IO_US_MAX) || (j->n == IO_STEPS)
        || ((j->n > 0u) && (after < j->step[j->n - 1u].after))
        || ((j->trigger == JOB_START) && (j->times != 1u) && (after >= j->period))) {
        return IO_ERR_RANGE;
    }
    j->step[j->n++] = (io_step_t){ after, value, (uint8_t)pin };
    return IO_OK;
}

io_ret_t io_go(io_t *io, uint32_t n, uint64_t now)
{
    if (n >= IO_JOBS) {
        return IO_ERR_RANGE;
    }
    io_job_t *j = &io->job[n];
    if (!io->on || (j->state != JOB_SETUP) || (j->n == 0u)) {
        return IO_ERR_STATE;
    }
    guard(io, true);
    if (j->trigger == JOB_START) {
        j->t0    = clock_now(io, now);
        j->state = JOB_RUNS;
        io_run(io, now);
    } else {
        j->state = JOB_READY;
    }
    guard(io, false);
    return IO_OK;
}

static void jobs_off(io_t *io)
{
    guard(io, true);
    for (uint32_t i = 0u; i < IO_JOBS; i++) {
        io->job[i].state = JOB_OFF;
        io->job[i].n     = 0u;
    }
    io->log_out = io->log_in;
    guard(io, false);
    vm_off(io);
}

/* a port without interrupts: the inputs are looked at here */
static void jobs_poll(io_t *io, uint64_t now)
{
    io->soft_now = now;
    for (uint8_t i = 0u; i < IO_PINS; i++) {
        io_pin_t *p = &io->pin[i];
        if (p->mode == IO_DI) {
            bool level = io->port->get(i);
            if (level != p->level) {
                p->level = level;
                io_edge(io, i, level, now);
            }
        }
    }
    io_run(io, now);
    vm_run(io, 0u);
}

/* messages of the handlers, and globals that have another value than the PC knows */
static bool vm_event(io_t *io, io_event_t *e, uint64_t now)
{
    vm_t *m = &io->vm;
    if (m->s_out != m->s_in) {
        uint32_t at = m->s_out % VM_SAYS;
        *e = (io_event_t){ .ts = m->say[at].ts, .value = m->say[at].id, .what = m->say[at].what, .n = m->say[at].n };
        memcpy(e->v, m->say[at].v, sizeof(e->v));
        __asm__ volatile("" ::: "memory");
        m->s_out++;
        return true;
    }
    if (m->missed || m->mute) {
        *e = (io_event_t){ .ts = now, .what = IO_FAIL, .n = 1u, .v = { m->missed ? (double)VM_MISSED : (double)VM_MUTE } };
        if (m->missed) {
            m->missed = false;
        } else {
            m->mute = false;
        }
        return true;
    }
    for (uint32_t k = 0u; m->on && (k < m->globals); k++) {
        uint32_t i = m->next;
        m->next = (i + 1u) % m->globals;
        if (now < m->told[i] + IO_GAP_US) {
            continue;
        }
        guard(io, true);                 /* 8 bytes: a handler could come between them */
        double v = m->g[i];
        guard(io, false);
        if (memcmp(&v, &m->said[i], sizeof(v)) != 0) {
            m->said[i] = v;
            m->told[i] = now;
            *e = (io_event_t){ .ts = now, .pin = (uint8_t)i, .what = IO_VAR, .n = 1u, .v = { v } };
            return true;
        }
    }
    return false;
}

static bool log_event(io_t *io, io_event_t *e)
{
    while (io->log_out != io->log_in) {
        uint32_t at = io->log_out % IO_LOG;
        *e = (io_event_t){ .ts = io->log[at].ts, .pin = io->log[at].pin, .value = io->log[at].value, .what = io->log[at].what };
        __asm__ volatile("" ::: "memory");
        io->log_out++;
        if (e->what == (uint8_t)IO_DONE) {
            return true;
        }
        io_pin_t *p = &io->pin[e->pin];
        if (credit(p, e->ts)) {
            p->said = e->value;
            p->at   = e->ts;
            return true;
        }
    }
    return false;
}

void io_safe(io_t *io)
{
    if (!io->on) {
        return;
    }
    io->on = false;
    jobs_off(io);
    for (uint32_t i = 0u; i < IO_PINS; i++) {
        uint8_t mode = io->pin[i].mode;
        if ((mode == IO_DO) || (mode == IO_PWM)) {
            put(io, i, io->pin[i].safe);
        } else if (mode != IO_OFF) {
            io->pin[i].mode = IO_OFF;    /* the next program has not asked for it */
            io->port->off((uint8_t)i);
        } else {
            /* not in use */
        }
    }
}

/* A change that was left out is no harm: the level at the end is looked at below */
static bool edge_event(io_t *io, io_event_t *e)
{
    uint8_t  i;
    bool     level;
    uint64_t ts;
    while ((io->port->edge != NULL) && io->port->edge(&i, &level, &ts)) {
        io_pin_t *p = &io->pin[i];
        if ((p->mode != IO_DI) || !p->told || ((uint32_t)level == p->value) || !credit(p, ts)) {
            continue;
        }
        p->value = level;
        p->at    = ts;
        *e = (io_event_t){ .ts = ts, .pin = i, .value = level, .what = IO_IN };
        return true;
    }
    return false;
}

bool io_event(io_t *io, io_event_t *e, uint64_t now)
{
    if (!io->on) {
        return false;
    }
    if (io->port->guard == NULL) {
        jobs_poll(io, now);
    }
    if (log_event(io, e) || vm_event(io, e, now)) {
        return true;
    }
    if (edge_event(io, e)) {
        return true;
    }
    for (uint32_t k = 0u; k < IO_PINS; k++) {
        uint8_t   i = io->next;
        io_pin_t *p = &io->pin[i];
        io->next = (uint8_t)((i + 1u) % IO_PINS);
        if (p->mode == IO_DI) {
            uint32_t v = io->port->get(i) ? 1u : 0u;
            if (p->told && ((v == p->value) || (now < p->at + IO_GAP_US))) {
                continue;
            }
            p->value = v;
            p->at    = now;
        } else if ((p->mode == IO_AI) && (now >= p->at)) {
            uint32_t mv = io->port->mv(i);
            if (mv == IO_NO_VALUE) {
                continue;
            }
            guard(io, true);
            bool other = !p->told || (p->value != mv);
            p->value = mv;
            p->told  = true;             /* before the handler looks at it */
            if (other) {
                vm_edge(io, i, (double)mv, now);
            }
            guard(io, false);
            p->at    = (now >= p->at + p->arg) ? (now + p->arg) : (p->at + p->arg);      /* no backlog */
        } else if (((p->mode == IO_DO) || (p->mode == IO_PWM)) && (p->value != p->said) && (now >= p->at + IO_GAP_US)) {
            uint32_t v = p->value;       /* some of its changes were left out: this is the last one */
            p->said = v;
            p->at   = now;
            *e = (io_event_t){ .ts = now, .pin = i, .value = v, .what = IO_OUT };
            return true;
        } else {
            continue;
        }
        p->told = true;
        *e = (io_event_t){ .ts = now, .pin = i, .value = p->value, .what = IO_IN };
        return true;
    }
    return false;
}

void io_init(io_t *io, const io_port_t *port)
{
    memset(io, 0, sizeof(*io));
    io->port = port;
}
