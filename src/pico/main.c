/* main.c - LIN adapter on a Raspberry Pi Pico 2 W
 *
 * Core 1: the wire. Nothing but this loop, no interrupts: it sees every byte a few microseconds after it came.
 * Core 0: USB, Wi-Fi, the line protocol, the pins for the PC (src/io) and the LED.
 * They share one lin_t; a spin lock is held for the time of one call, a few microseconds. */
#include "board.h"
#include "io.h"
#include "led.h"
#include "lin.h"
#include "proto.h"
#include "wifi.h"
#ifdef SIMULATED_BUS
#include "sim.h"
#endif

#include "hardware/adc.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/pwm.h"
#include "hardware/uart.h"
#include "pico/bootrom.h"
#include "pico/critical_section.h"
#include "pico/cyw43_arch.h"
#include "pico/flash.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"
#include "tusb.h"

static lin_t              Lin;
static proto_t            Proto;
static io_t               Io;
static critical_section_t Lock;

static void lock(void)   { critical_section_enter_blocking(&Lock); }
static void unlock(void) { critical_section_exit(&Lock); }

#ifdef SIMULATED_BUS
/* ------------------------------ no wire: src/sim ------------------------------ */
#define Port Sim_Port

static void wire_init(void) { }          /* the pins stay as they are after a reset */

static void core1_main(void)
{
    (void)flash_safe_execute_core_init();
    for (;;) {
        lock();
        sim_step(time_us_64());
        unlock();
        busy_wait_us_32(2u);
    }
}
#else
/* ------------------------------ the wire ------------------------------ */
static void port_set_baud(void *ctx, uint32_t baud)
{
    (void)ctx;
    (void)uart_set_baudrate(LIN_UART, baud);
}

static void port_tx(void *ctx, uint8_t byte)
{
    (void)ctx;
    uart_get_hw(LIN_UART)->dr = byte;    /* never more than two waiting, the FIFO holds 32 */
}

static void port_low(void *ctx, bool on)
{
    (void)ctx;
    /* at the pin, past the UART: exact length, and its receiver goes on reading the echo */
    gpio_set_outover(LIN_PIN_TX, on ? GPIO_OVERRIDE_LOW : GPIO_OVERRIDE_NORMAL);
}

static void port_enable(void *ctx, bool on)
{
    (void)ctx;
    gpio_put(LIN_PIN_SLP_N, on);
}

static const lin_port_t Port = { port_set_baud, port_tx, port_low, port_enable };

static void wire_init(void)
{
    gpio_init(LIN_PIN_SLP_N);
    gpio_put(LIN_PIN_SLP_N, false);
    gpio_set_dir(LIN_PIN_SLP_N, GPIO_OUT);
    (void)uart_init(LIN_UART, 19200u);
    uart_set_format(LIN_UART, 8u, 1u, UART_PARITY_NONE);
    gpio_set_function(LIN_PIN_TX, GPIO_FUNC_UART);
    gpio_set_function(LIN_PIN_RX, GPIO_FUNC_UART);
    gpio_pull_up(LIN_PIN_RX);            /* RXD of the TJA1021 is open drain */
}

static void core1_main(void)
{
    (void)flash_safe_execute_core_init();        /* it waits in RAM while core 0 writes the settings, never with an open channel */
    for (;;) {
        lock();
        uint64_t now = time_us_64();
        while (uart_is_readable(LIN_UART)) {
            uint32_t dr   = uart_get_hw(LIN_UART)->dr;
            uint8_t  byte = (uint8_t)(dr & UART_UARTDR_DATA_BITS);
            bool     fe   = (dr & UART_UARTDR_FE_BITS) != 0u;
            bool     brk  = ((dr & UART_UARTDR_BE_BITS) != 0u) || (fe && (byte == 0u));
            lin_rx(&Lin, byte, brk, fe || ((dr & UART_UARTDR_OE_BITS) != 0u), now);
        }
        lin_step(&Lin, now);
        unlock();
        busy_wait_us_32(2u);             /* lets core 0 have the lock */
    }
}

#endif

/* ------------------------------ the pins for the PC ------------------------------ */
#define ADC_MV      3300u                /* the reference is the 3.3 V of the board, about 1 % */
#define ADC_SAMPLES 16u                  /* 2 us each */

static void pin_off(uint8_t pin)
{
    if (pin < NUM_BANK0_GPIOS) {
        gpio_deinit(pin);
        gpio_disable_pulls(pin);
    }
}

/* No pull-down on offer: the inputs of this chip (stepping A2) can hang at 2 V with it */
static void pin_in(uint8_t pin, bool up)
{
    gpio_init(pin);                      /* an input */
    gpio_set_pulls(pin, up, false);
}

static void pin_out(uint8_t pin, bool level)
{
    gpio_init(pin);
    gpio_disable_pulls(pin);
    gpio_put(pin, level);
    gpio_set_dir(pin, GPIO_OUT);
}

static void pin_put(uint8_t pin, bool level) { gpio_put(pin, level); }
static bool pin_get(uint8_t pin)             { return gpio_get(pin); }

static void pin_duty(uint8_t pin, uint32_t hz, uint32_t duty)
{
    uint32_t div16, top;
    io_pwm_calc(clock_get_hz(clk_sys), hz, &div16, &top);
    pwm_set_gpio_level(pin, (uint16_t)(((uint64_t)(top + 1u) * duty + IO_DUTY_MAX / 2u) / IO_DUTY_MAX));
}

static void pin_pwm(uint8_t pin, uint32_t hz, uint32_t duty)
{
    uint32_t div16, top;
    uint     slice = pwm_gpio_to_slice_num(pin);
    io_pwm_calc(clock_get_hz(clk_sys), hz, &div16, &top);
    pwm_set_clkdiv_int_frac4(slice, (uint8_t)(div16 / 16u), (uint8_t)(div16 % 16u));
    pwm_set_wrap(slice, (uint16_t)top);
    pin_duty(pin, hz, duty);
    pwm_set_enabled(slice, true);
    gpio_disable_pulls(pin);
    gpio_set_function(pin, GPIO_FUNC_PWM);
}

static void pin_analog(uint8_t pin)
{
    if (pin == IO_TEMP) {
        adc_set_temp_sensor_enabled(true);
    } else {
        adc_gpio_init(pin);
    }
}

static uint32_t pin_mv(uint8_t pin)
{
    uint32_t sum = 0u;
    adc_select_input((pin == IO_TEMP) ? ADC_TEMPERATURE_CHANNEL_NUM : (uint)(pin - ADC_BASE_PIN));
    (void)adc_read();                    /* the first one after a change still has some of the other input */
    for (uint32_t i = 0u; i < ADC_SAMPLES; i++) {
        sum += adc_read();
    }
    return (sum * ADC_MV + 4096u * ADC_SAMPLES / 2u) / (4096u * ADC_SAMPLES);
}

static const io_port_t Pins = { pin_off, pin_in, pin_out, pin_put, pin_get, pin_pwm, pin_duty, pin_analog, pin_mv };

/* ------------------------------ the LED ------------------------------ */
/* On a Pico W it hangs at the Wi-Fi chip. Over USB the adapter works without that chip, too */
static bool HasRadio;

static void led_poll(void)
{
    static bool lit;
    uint64_t    now = time_us_64();
    lock();
    led_state_t state = led_state(&Lin, now);
    unlock();
    if ((state == LED_READY) && Io.on) {
        state = LED_QUIET;               /* connected, but without LIN */
    }
    bool want = led_on(state, now);
    if (HasRadio && (want != lit)) {       /* only when it changes: this talks to the other chip */
        lit = want;
        cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, want);
    }
}

/* ------------------------------ the PC ------------------------------ */
/* Opening the port with 1200 baud starts the boot loader: a new firmware without pressing BOOTSEL */
void tud_cdc_line_coding_cb(uint8_t itf, cdc_line_coding_t const *coding)
{
    (void)itf;
    if (coding->bit_rate == 1200u) {
        lock();
        lin_close(&Lin);
        unlock();
        io_safe(&Io);
        reset_usb_boot(0u, 0u);
    }
}

int main(void)
{
    critical_section_init(&Lock);
    wire_init();
    lin_init(&Lin, &Port, NULL);
#ifdef SIMULATED_BUS
    sim_init(&Lin);
#endif
    proto_init(&Proto, &Lin, MODEL, FIRMWARE, lock, unlock);
    adc_init();
    io_init(&Io, &Pins);
    proto_use_io(&Proto, &Io);
    /* The driver starts its chip only when the LED is set for the first time, and that takes a moment:
     * do it here, before USB and the LIN loop run */
    HasRadio = (cyw43_arch_init() == 0) && (cyw43_gpio_set(&cyw43_state, CYW43_WL_GPIO_LED_PIN, false) == 0);
    if (HasRadio) {
        wifi_init(&Lin, MODEL, FIRMWARE, lock, unlock);
        proto_use_io(&Net.proto, &Io);
        Proto.more     = net_command;
        Proto.more_ctx = &Net;
    }
    (void)tusb_init();
    multicore_launch_core1(core1_main);

    bool there = false;
    for (;;) {
        tud_task();
        led_poll();
        if (HasRadio) {
            wifi_poll();
        }
        bool now_there = tud_cdc_connected();        /* DTR: a program has opened the port */
        if (!now_there) {
            if (there) {
                proto_disconnect(&Proto);
                tud_cdc_read_flush();
                (void)tud_cdc_write_clear();
            }
            there = false;
            continue;
        }
        there = true;
        while (proto_ready(&Proto) && (tud_cdc_available() > 0u)) {
            proto_feed(&Proto, (char)tud_cdc_read_char(), time_us_64());
        }
        proto_poll(&Proto, time_us_64());

        size_t      n;
        const char *s    = proto_output(&Proto, &n);
        uint32_t    room = tud_cdc_write_available();
        if ((n > 0u) && (room > 0u)) {
            proto_sent(&Proto, tud_cdc_write(s, (n < room) ? (uint32_t)n : room));
        }
        (void)tud_cdc_write_flush();
    }
}
