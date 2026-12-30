/* pins.c - see pins.h */
#include "pins.h"
#include <stddef.h>

test_pin_t Pin[IO_PINS];

static void off(uint8_t p)                                   { Pin[p] = (test_pin_t){ 'z', 0u, 0u }; }
static void in(uint8_t p, bool up)                           { Pin[p] = (test_pin_t){ up ? 'u' : 'i', 0u, 0u }; }
static void out(uint8_t p, bool level)                       { Pin[p] = (test_pin_t){ 'o', level, 0u }; }
static void put(uint8_t p, bool level)                       { Pin[p].value = level; }
static void pwm(uint8_t p, uint32_t hz, uint32_t duty)       { Pin[p] = (test_pin_t){ 'p', duty, hz }; }
static void duty(uint8_t p, uint32_t hz, uint32_t d)         { (void)hz; Pin[p].value = d; }
static void analog(uint8_t p)                                { Pin[p] = (test_pin_t){ 'a', 0u, 0u }; }

static bool get(uint8_t p)
{
    const test_pin_t *from = &Pin[(p >= 16u) ? (p - 8u) : p];
    return (from->mode == 'o') ? (from->value != 0u) : (Pin[p].mode == 'u');
}

static uint32_t mv(uint8_t p)
{
    if (p == IO_TEMP) {
        return 706u;                     /* 27 degrees */
    }
    const test_pin_t *from = &Pin[(p == 26u) ? 2u : (p == 27u) ? 15u : 7u];
    return (from->mode == 'p') ? (from->value * 3300u / IO_DUTY_MAX) : ((from->mode == 'o') && (from->value != 0u)) ? 3300u : 0u;
}

const io_port_t Test_Pins = { off, in, out, put, get, pwm, duty, analog, mv, NULL, NULL, NULL, NULL, NULL };
