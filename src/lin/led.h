/* led.h - what the LED of the board shows. Knows no chip.
 *
 *   one short flash every 2 s    ready, no channel open
 *   slow blinking                channel open, nothing on the bus (or asleep)
 *   fast flicker                 good frames
 *   two flashes, pause           damaged frames, a second master, or nobody answers
 *   three flashes, pause         the adapter does not hear itself: 12 V, SLP_N, wires
 *
 * Always on or always off is none of them: no power, no firmware, or it hangs. */
#ifndef LED_H
#define LED_H

#include "lin.h"

typedef enum { LED_READY, LED_QUIET, LED_GOOD, LED_ERROR, LED_NOBUS } led_state_t;

led_state_t led_state(const lin_t *l, uint64_t now);
bool        led_on(led_state_t state, uint64_t now);

#endif
