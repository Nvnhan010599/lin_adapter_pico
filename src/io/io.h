/* io.h - digital, PWM and analog pins for the PC, next to the LIN channel. Knows no chip: the pins are behind io_port_t.
 *
 * An output has a safe value. It takes it when it is set up, and again when the PC goes away or says nothing for 2 s.
 * Before that, after a reset, every pin is an open input: a circuit that must not float needs its own resistor. */
#ifndef IO_H
#define IO_H

#include "vm.h"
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
#define IO_JOBS         16u              /* rules and sequences that the Pico does by itself */
#define IO_STEPS        64u              /* of one job */
#define IO_US_MAX       60000000u        /* time of a step, period */
#define IO_PERIOD_MIN   100u
#define IO_LOG          512u             /* what the jobs have done, on its way to the PC */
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
    /* The four below only when jobs are run by interrupts: io_edge() for every change of an input, io_run() at the time asked for */
    uint64_t (*clock)(void);
    void     (*wake)(uint64_t at);                   /* call io_run then; IO_NEVER: not needed any more */
    void     (*kick)(void);                          /* call vm_run soon, where all these interrupts come through */
    void     (*guard)(bool on);                      /* keep those interrupts away for a moment; NULL: no interrupts */
} io_port_t;

#define IO_NEVER        UINT64_MAX

/* A job: steps at fixed times after its trigger. Trigger: a change of an input, or GO. */
typedef enum { JOB_OFF, JOB_SETUP, JOB_READY, JOB_RUNS } job_state_t;
typedef enum { JOB_START, JOB_RISE, JOB_FALL } job_trigger_t;
typedef struct { uint32_t after; uint32_t value; uint8_t pin; } io_step_t;
typedef struct {
    volatile uint8_t state;
    uint8_t   trigger, pin;
    uint8_t   n, next;
    uint32_t  times, done;               /* times 0: for ever */
    uint32_t  period;
    uint64_t  t0;
    io_step_t step[IO_STEPS];
} io_job_t;
/* DONE: pin is the number of the job, value how often it ran. The others are of vm.c, VAR: a global has another value */
typedef enum { IO_IN, IO_OUT, IO_DONE, IO_VAR, IO_SAY, IO_FAIL, IO_PUB } io_what_t;

typedef struct {
    uint8_t  mode;
    bool     told;                       /* `value` was reported */
    uint32_t value;                      /* last one reported, or put out */
    uint32_t safe;
    uint32_t arg;                        /* PWM: Hz; analog: period in us */
    uint64_t at;                         /* DI: last report; AI: next value */
    uint32_t credit;                     /* DI: reports that are allowed now */
    uint64_t credit_at;
    uint32_t said;                       /* outputs: the value that the PC knows */
    bool     level;                      /* without interrupts: for the triggers */
} io_pin_t;

typedef struct io_s {
    const io_port_t *port;
    io_pin_t         pin[IO_PINS];
    uint8_t          next;               /* takes turns */
    bool             on;                 /* a PC uses the pins */
    const void      *owner;              /* which one; used by proto.c only */
    io_job_t         job[IO_JOBS];
    struct { uint64_t ts; uint32_t value; uint8_t pin; uint8_t what; } log[IO_LOG];
    volatile uint32_t log_in, log_out;
    vm_t             vm;                 /* the handlers of scripts */
    /* the LIN channel for those handlers; set by proto.c, NULL: none. publish: 0 no, 1 yes, 2 yes and it is other data */
    bool           (*heard)(void *ctx, vm_frame_t *f);
    int            (*publish)(void *ctx, uint8_t id, const uint8_t *data, uint8_t len);
    void            *bus;
    uint64_t         soft_now;           /* the time, for a port without clock */
} io_t;

typedef struct {
    uint64_t ts;
    uint8_t  pin;                        /* VAR: number of the global */
    uint32_t value;                      /* SAY: which message; FAIL: where */
    uint8_t  what, n;
    double   v[VM_VALUES];
} io_event_t;

void     io_init(io_t *io, const io_port_t *port);
/* safe: DO 0 or 1, PWM duty. arg: DI pull-up, PWM Hz, AI milliseconds */
io_ret_t io_setup(io_t *io, uint32_t pin, io_mode_t mode, uint32_t safe, uint32_t arg, uint64_t now);
io_ret_t io_set(io_t *io, uint32_t pin, uint32_t value);
void     io_safe(io_t *io);              /* nobody uses the pins any more */
bool     io_event(io_t *io, io_event_t *e, uint64_t now);        /* call it only when the event can be passed on */

/* n: 0 to IO_JOBS - 1. Set up, add steps in the order of their times, go */
io_ret_t io_job(io_t *io, uint32_t n, job_trigger_t trigger, uint32_t pin, uint32_t times, uint32_t period);
io_ret_t io_step(io_t *io, uint32_t n, uint32_t after, uint32_t pin, uint32_t value);
io_ret_t io_go(io_t *io, uint32_t n, uint64_t now);
io_ret_t io_job_off(io_t *io, uint32_t n);
void     io_edge(io_t *io, uint8_t pin, bool level, uint64_t ts);    /* from the interrupts of the port */
void     io_run(io_t *io, uint64_t now);
void     io_put_now(io_t *io, uint32_t pin, uint32_t value);     /* for vm.c: an output with a right value */

/* divider (1/16) and top of a PWM counter; the period is (top + 1) * div / 16 clocks */
void     io_pwm_calc(uint32_t clock, uint32_t hz, uint32_t *div16, uint32_t *top);

#endif
