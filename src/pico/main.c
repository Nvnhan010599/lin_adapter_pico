/* main.c - LIN adapter on a Raspberry Pi Pico 2 W
 *
 * Core 1: the wire. Nothing but this loop, no interrupts: it sees every byte a few microseconds after it came.
 * Core 0: USB, Wi-Fi, the line protocol, the pins for the PC (src/io; interrupts, DMA of the ADC) and the LED.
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
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/pwm.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#include "hardware/uart.h"
#include "pico/bootrom.h"
#include "pico/critical_section.h"
#include "pico/cyw43_arch.h"
#include "pico/flash.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"
#include "tusb.h"
#include <string.h>

static lin_t              Lin;
static proto_t            Proto;
static io_t               Io;
static critical_section_t Lock;

static void lock(void)   { critical_section_enter_blocking(&Lock); }
static void unlock(void) { critical_section_exit(&Lock); }

/* Core 1 tells core 0 at once that a good frame is there: a handler has time until the next header */
static int Bell;

static void tell(void)
{
    static uint32_t told;
    if (Lin.heard_in != told) {
        told = Lin.heard_in;
        multicore_doorbell_set_other_core((uint)Bell);
    }
}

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
        tell();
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
        tell();
        busy_wait_us_32(2u);             /* lets core 0 have the lock */
    }
}

#endif

/* ------------------------------ the pins for the PC ------------------------------ */
/* Changes of the inputs: an interrupt of core 0 notes the time, the main loop passes them on. Core 1 has no part in it. */
#define EDGES       2048u
#define STORM       100u                 /* changes of one pin in about 1 ms: then it is only looked at for a while */

typedef struct { uint64_t ts; uint8_t pin; bool level; } edge_t;
static edge_t            Edge[EDGES];
static volatile uint32_t EdgeIn, EdgeOut;
static struct { uint32_t ms; uint32_t n; volatile bool off, level; } Storm[NUM_BANK0_GPIOS];
static volatile bool     Stormy;

static void note_edge(uint8_t pin, bool level, uint64_t ts)
{
    Storm[pin].level = level;
    io_edge(&Io, pin, level, ts);        /* first of all the rules: they answer at once */
    uint32_t in = EdgeIn;
    if (in - EdgeOut < EDGES) {          /* full: left out, the last level is reported all the same */
        Edge[in % EDGES] = (edge_t){ ts, pin, level };
        __compiler_memory_barrier();
        EdgeIn = in + 1u;
    }
}

static void on_edge(uint pin, uint32_t events)
{
    uint64_t ts = time_us_64();
    uint32_t ms = (uint32_t)(ts >> 10);
    if (Storm[pin].ms != ms) {
        Storm[pin].ms = ms;
        Storm[pin].n  = 0u;
    }
    if (++Storm[pin].n > STORM) {
        gpio_set_irq_enabled(pin, GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL, false);
        Storm[pin].off = true;
        Stormy         = true;
    }
    if ((events & (GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL)) == (GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL)) {
        bool now = gpio_get(pin);        /* a pulse shorter than the way to here */
        note_edge((uint8_t)pin, !now, ts);
        note_edge((uint8_t)pin, now, ts);
    } else {
        note_edge((uint8_t)pin, (events & GPIO_IRQ_EDGE_RISE) != 0u, ts);
    }
}

static bool pin_edge(uint8_t *pin, bool *level, uint64_t *ts)
{
    uint32_t out = EdgeOut;
    if (out == EdgeIn) {
        if (Stormy) {
            uint32_t ms = (uint32_t)(time_us_64() >> 10);
            Stormy = false;
            for (uint i = 0u; i < NUM_BANK0_GPIOS; i++) {
                if (Storm[i].off && (ms - Storm[i].ms >= 10u)) {
                    Storm[i].off = false;
                    uint32_t irq = save_and_disable_interrupts();
                    gpio_set_irq_enabled(i, GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL, true);
                    bool last = gpio_get(i);
                    if (last != Storm[i].level) {                /* rules and handlers must know how it has ended */
                        note_edge((uint8_t)i, last, time_us_64());
                    }
                    restore_interrupts(irq);
                } else if (Storm[i].off) {
                    Stormy = true;
                } else {
                    /* quiet */
                }
            }
        }
        return false;
    }
    __compiler_memory_barrier();
    *pin   = Edge[out % EDGES].pin;
    *level = Edge[out % EDGES].level;
    *ts    = Edge[out % EDGES].ts;
    __compiler_memory_barrier();
    EdgeOut = out + 1u;
    return true;
}

static void edges(uint8_t pin, bool on)
{
    if (pin < NUM_BANK0_GPIOS) {
        Storm[pin].off = false;
        gpio_set_irq_enabled(pin, GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL, on);
    }
}

/* Analog: the converter never stops, a DMA channel fills a ring, the main loop adds up. So a value is the mean of all the time
 * since the last one, and a PWM signal needs no filter. */
#define ADC_MV      3300u                /* the reference is the 3.3 V of the board, about 1 % */
#define ADC_HZ      200000u              /* all inputs together */
#define ADC_BITS    15u                  /* size of the ring in bytes: 82 ms */
#define ADC_RING    ((1u << ADC_BITS) / 2u)
#define ADC_LATE_US 60000u               /* not looked at for so long: begin again, the ring may have been round */

static uint16_t AdcRing[ADC_RING] __attribute__((aligned(1u << ADC_BITS)));
static struct {
    int      dma;
    uint32_t mask;                       /* inputs that take turns */
    uint8_t  order[8], n, turn;
    uint32_t pos;
    uint64_t seen;
    uint64_t sum[8];
    uint32_t count[8];
} Adc;

static uint adc_of(uint8_t pin) { return (pin == IO_TEMP) ? ADC_TEMPERATURE_CHANNEL_NUM : (uint)(pin - ADC_BASE_PIN); }

static void adc_begin(void)
{
    adc_run(false);
    while ((adc_hw->cs & ADC_CS_READY_BITS) == 0u) { tight_loop_contents(); }
    dma_channel_abort((uint)Adc.dma);
    adc_fifo_drain();
    Adc.n = Adc.turn = 0u;
    Adc.pos  = 0u;
    Adc.seen = time_us_64();
    memset(Adc.sum, 0, sizeof(Adc.sum));
    memset(Adc.count, 0, sizeof(Adc.count));
    for (uint8_t i = 0u; i < 8u; i++) {
        if ((Adc.mask & (1u << i)) != 0u) {
            Adc.order[Adc.n++] = i;
        }
    }
    if (Adc.n == 0u) {
        return;
    }
    adc_select_input(Adc.order[0]);      /* the first one; then upwards and round */
    adc_set_round_robin(Adc.mask);
    adc_fifo_setup(true, true, 1u, false, false);
    adc_set_clkdiv((float)(clock_get_hz(clk_adc) / ADC_HZ - 1u));
    dma_channel_config c = dma_channel_get_default_config((uint)Adc.dma);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_16);
    channel_config_set_read_increment(&c, false);
    channel_config_set_write_increment(&c, true);
    channel_config_set_ring(&c, true, ADC_BITS);
    channel_config_set_dreq(&c, DREQ_ADC);
    dma_channel_configure((uint)Adc.dma, &c, AdcRing, &adc_hw->fifo, dma_encode_endless_transfer_count(), true);
    adc_run(true);
}

static void adc_use(uint8_t pin, bool on)
{
    if ((pin != IO_TEMP) && ((pin < ADC_BASE_PIN) || (pin > ADC_BASE_PIN + 2u))) {
        return;
    }
    uint32_t bit = 1u << adc_of(pin);
    if (((Adc.mask & bit) != 0u) != on) {
        Adc.mask ^= bit;
        adc_begin();
    }
}

static void adc_poll(void)
{
    if (Adc.n == 0u) {
        return;
    }
    uint64_t now = time_us_64();
    if (now - Adc.seen > ADC_LATE_US) {
        adc_begin();
        return;
    }
    Adc.seen = now;
    uint32_t to = ((uint32_t)dma_channel_hw_addr((uint)Adc.dma)->write_addr - (uint32_t)(uintptr_t)AdcRing) / 2u % ADC_RING;
    while (Adc.pos != to) {
        uint8_t i = Adc.order[Adc.turn];
        Adc.sum[i] += AdcRing[Adc.pos] & 0xFFFu;
        Adc.count[i]++;
        Adc.turn = (uint8_t)((Adc.turn + 1u) % Adc.n);
        Adc.pos  = (Adc.pos + 1u) % ADC_RING;
    }
}

static void pin_off(uint8_t pin)
{
    adc_use(pin, false);
    edges(pin, false);
    if (pin < NUM_BANK0_GPIOS) {
        gpio_deinit(pin);
        gpio_disable_pulls(pin);
    }
}

/* No pull-down on offer: the inputs of this chip (stepping A2) can hang at 2 V with it */
static void pin_in(uint8_t pin, bool up)
{
    adc_use(pin, false);
    gpio_init(pin);                      /* an input */
    gpio_set_pulls(pin, up, false);
    edges(pin, true);
}

static void pin_out(uint8_t pin, bool level)
{
    adc_use(pin, false);
    edges(pin, false);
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
    adc_use(pin, false);
    edges(pin, false);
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
    edges(pin, false);
    if (pin == IO_TEMP) {
        adc_set_temp_sensor_enabled(true);
    } else {
        adc_gpio_init(pin);
    }
    adc_use(pin, true);
}

static uint32_t pin_mv(uint8_t pin)
{
    adc_poll();
    uint     i = adc_of(pin);
    uint32_t n = Adc.count[i];
    if (n == 0u) {
        return IO_NO_VALUE;
    }
    uint32_t mv = (uint32_t)((Adc.sum[i] * ADC_MV + 2048u * (uint64_t)n) / (4096u * (uint64_t)n));
    Adc.sum[i]   = 0u;
    Adc.count[i] = 0u;
    return mv;
}

/* The jobs: an alarm of the timer for the next step */
static int      Alarm;
static uint32_t Guarded;

static uint64_t pin_clock(void) { return time_us_64(); }

static void pin_guard(bool on)
{
    if (on) {
        Guarded = save_and_disable_interrupts();
    } else {
        restore_interrupts(Guarded);
    }
}

static void on_alarm(uint num)
{
    (void)num;
    io_run(&Io, time_us_64());
}

static void pin_wake(uint64_t at)
{
    if (at == IO_NEVER) {
        hardware_alarm_cancel((uint)Alarm);
    } else if (hardware_alarm_set_target((uint)Alarm, from_us_since_boot(at))) {
        hardware_alarm_force_irq((uint)Alarm);       /* the time has just passed */
    } else {
        /* it comes by itself */
    }
}

/* The handlers of scripts: the lowest of all interrupts of this core, edges and the alarm come through at any time.
 * After a slice with work left it is the turn of the main loop: a script that is too slow must not cut off the PC. */
#define SLICE_US    500u
static uint          Soft;
static volatile bool Tired;

static void on_soft(void)
{
    vm_run(&Io, SLICE_US);
    Tired = vm_waits(&Io);
}

static void pin_kick(void)
{
    if (!Tired) {
        irq_set_pending(Soft);
    }
}

static void on_bell(void)
{
    multicore_doorbell_clear_current_core((uint)Bell);
    if (Io.vm.on) {
        irq_set_pending(Soft);
    }
}

static void vm_poll(void)
{
    if (vm_waits(&Io)) {
        Tired = false;
        irq_set_pending(Soft);
    }
}

static void pins_init(void)
{
    Bell = multicore_doorbell_claim_unused(3u, true);
    irq_set_exclusive_handler(multicore_doorbell_irq_num((uint)Bell), on_bell);
    irq_set_enabled(multicore_doorbell_irq_num((uint)Bell), true);
    Soft = (uint)user_irq_claim_unused(true);
    irq_set_exclusive_handler(Soft, on_soft);
    irq_set_priority(Soft, PICO_LOWEST_IRQ_PRIORITY);
    irq_set_enabled(Soft, true);
    Alarm = hardware_alarm_claim_unused(true);
    hardware_alarm_set_callback((uint)Alarm, on_alarm);
    adc_init();
    Adc.dma = dma_claim_unused_channel(true);
    gpio_set_irq_callback(on_edge);
    irq_set_enabled(IO_IRQ_BANK0, true);
}

static const io_port_t Pins = { pin_off, pin_in, pin_out, pin_put, pin_get, pin_pwm, pin_duty, pin_analog, pin_mv, pin_edge, pin_clock, pin_wake, pin_kick, pin_guard };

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
    pins_init();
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
        adc_poll();
        vm_poll();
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
