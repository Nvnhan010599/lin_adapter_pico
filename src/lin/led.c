/* led.c - see led.h */
#include "led.h"

#define STEP_US     100000u
#define SHOW_US     1000000u             /* a good frame counts so long: longer than any usual schedule table */
#define SHOW_BAD_US 2000000u             /* a single error can be seen */

static bool recent(uint64_t at, uint64_t span, uint64_t now)
{
    return (at != 0u) && (now < at + span);
}

led_state_t led_state(const lin_t *l, uint64_t now)
{
    if (!l->open) {
        return LED_READY;
    }
    if (l->nobus) {
        return LED_NOBUS;
    }
    if (recent(l->last_bad, SHOW_BAD_US, now)) {
        return LED_ERROR;
    }
    if (recent(l->last_good, SHOW_US, now)) {
        return LED_GOOD;                 /* also when some slaves are missing: that is usual on a test bench */
    }
    return recent(l->last_silent, SHOW_US, now) ? LED_ERROR : LED_QUIET;
}

bool led_on(led_state_t state, uint64_t now)
{
    static const struct {
        uint8_t  steps;                  /* length of the pattern */
        uint32_t on;                     /* bit 0 = first step */
    } pattern[] = {
        [LED_READY] = { 5u, 0x003u },  [LED_QUIET] = { 25u, 0xFFFFFu }, [LED_GOOD] = { 1u, 0x001u },
        [LED_ERROR] = { 10u, 0x005u }, [LED_NOBUS] = { 12u, 0x015u },
    };
    return ((pattern[state].on >> ((now / STEP_US) % pattern[state].steps)) & 1u) != 0u;
}
