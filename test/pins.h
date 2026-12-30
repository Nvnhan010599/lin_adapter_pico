/* pins.h - simulated pins for the tests: GP8..GP14 are wired to GP16..GP22, GP15 to GP27, GP2 and GP7 to GP26
 * and GP28 (PWM is filtered). An open input reads its pull-up. */
#ifndef PINS_H
#define PINS_H

#include "io.h"

typedef struct { char mode; uint32_t value, hz; } test_pin_t;    /* mode: 'z', 'i', 'u' (pull-up), 'o', 'p', 'a' */

extern test_pin_t      Pin[IO_PINS];
extern const io_port_t Test_Pins;

#endif
