/* io.h - digital, PWM and analog pins for the PC, next to the LIN channel. Knows no chip: the pins are behind io_port_t.
 *
 * An output has a safe value. It takes it when it is set up, and again when the PC goes away or says nothing for 2 s.
 * Before that, after a reset, every pin is an open input: a circuit that must not float needs its own resistor. */
#ifndef IO_H
#define IO_H

#include <stdbool.h>
#include <stdint.h>

#define IO_PINS         31u              /* GP0 to GP29, and: */
#define IO_TEMP         30u              /* the temperature sensor of the chip, as an analog input */
#define IO_DUTY_MAX     10000u           /* 0.01 % */
#define IO_HZ_MIN       10u
#define IO_HZ_MAX       100000u
#define IO_AI_MS_MAX    60000u
#define IO_GAP_US       1000u            /* without `edge`, or when it has missed some: at most one report per ms, and always the last level */
#define IO_EDGE_US      500u             /* with `edge`: so many us per report in the long run, per pin */
#define IO_BURST        200u             /* and so many at once */
#define IO_NO_VALUE     0xFFFFFFFFu      /* mv: nothing measured yet */

typedef enum { IO_OFF, IO_DI, IO_DO, IO_PWM, IO_AI } io_mode_t;
typedef enum { IO_OK, IO_ERR_STATE, IO_ERR_RANGE, IO_ERR_UNKNOWN, IO_ERR_BUSY } io_ret_t;

typedef struct {
    void     (*off)(uint8_t pin);                    /* open input without pull */
    void     (*in)(uint8_t pin, bool up);
    void     (*out)(uint8_t pin, bool level);        /* sets the level before the direction */
    void     (*put)(uint8_t pin, bool level);
    bool     (*get)(uint8_t pin);
    void     (*pwm)(uint8_t pin, uint32_t hz, uint32_t duty);
    void     (*duty)(uint8_t pin, uint32_t hz, uint32_t duty);
    void     (*analog)(uint8_t pin);
    uint32_t (*mv)(uint8_t pin);                     /* the mean since the last call, or IO_NO_VALUE */
    bool     (*edge)(uint8_t *pin, bool *level, uint64_t *ts);       /* next change of an input that was caught; may be NULL */
} io_port_t;

typedef struct {
    uint8_t  mode;
    bool     told;                       /* `value` was reported */
    uint32_t value;                      /* last one reported, or put out */
    uint32_t safe;
    uint32_t arg;                        /* PWM: Hz; analog: period in us */
    uint64_t at;                         /* DI: last report; AI: next value */
    uint32_t credit;                     /* DI: reports that are allowed now */
    uint64_t credit_at;
} io_pin_t;

typedef struct {
    const io_port_t *port;
    io_pin_t         pin[IO_PINS];
    uint8_t          next;               /* takes turns */
    bool             on;                 /* a PC uses the pins */
    const void      *owner;              /* which one; used by proto.c only */
} io_t;

typedef struct { uint64_t ts; uint8_t pin; uint32_t value; } io_event_t;

void     io_init(io_t *io, const io_port_t *port);
/* safe: DO 0 or 1, PWM duty. arg: DI pull-up, PWM Hz, AI milliseconds */
io_ret_t io_setup(io_t *io, uint32_t pin, io_mode_t mode, uint32_t safe, uint32_t arg, uint64_t now);
io_ret_t io_set(io_t *io, uint32_t pin, uint32_t value);
void     io_safe(io_t *io);              /* nobody uses the pins any more */
bool     io_event(io_t *io, io_event_t *e, uint64_t now);        /* call it only when the event can be passed on */

/* divider (1/16) and top of a PWM counter; the period is (top + 1) * div / 16 clocks */
void     io_pwm_calc(uint32_t clock, uint32_t hz, uint32_t *div16, uint32_t *top);

#endif
