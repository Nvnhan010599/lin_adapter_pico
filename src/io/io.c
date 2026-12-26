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
    *p = (io_pin_t){ .mode = (uint8_t)mode, .safe = safe, .value = safe, .arg = arg, .at = now };
    switch (mode) {
    case IO_DI:  io->port->in(n, arg != 0u); p->at = 0u;            break;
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
    put(io, pin, value);
    return IO_OK;
}

void io_safe(io_t *io)
{
    if (!io->on) {
        return;
    }
    io->on = false;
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

bool io_event(io_t *io, io_event_t *e, uint64_t now)
{
    if (!io->on) {
        return false;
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
            p->value = io->port->mv(i);
            p->at    = (now >= p->at + p->arg) ? (now + p->arg) : (p->at + p->arg);      /* no backlog */
        } else {
            continue;
        }
        p->told = true;
        *e = (io_event_t){ now, i, p->value };
        return true;
    }
    return false;
}

void io_init(io_t *io, const io_port_t *port)
{
    memset(io, 0, sizeof(*io));
    io->port = port;
}
