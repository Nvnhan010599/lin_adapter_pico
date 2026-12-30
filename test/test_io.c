/* test_io.c - the pins, driven by the lines of the protocol */
#include "pins.h"
#include "proto.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int Fails, Checks;
#define CHECK(c) do { Checks++; if (!(c)) { Fails++; printf("FAIL %s:%d %s\n", __func__, __LINE__, #c); } } while (0)
#define SAY(line, reply) do { Checks++; const char *g_ = say(line); \
    if (strcmp(g_, reply) != 0) { Fails++; printf("FAIL %s:%d %s\n  got  \"%s\"\n  want \"%s\"\n", __func__, __LINE__, line, g_, reply); } } while (0)

static void p_baud(void *c, uint32_t b) { (void)c; (void)b; }
static void p_tx(void *c, uint8_t b)    { (void)c; (void)b; }
static void p_bool(void *c, bool b)     { (void)c; (void)b; }
static const lin_port_t NoWire = { p_baud, p_tx, p_bool, p_bool };

static lin_t    L;
static io_t     Io;
static proto_t  P;
static uint64_t Now;
static bool     Reads = true;

/* what was said since the last call, lines joined by | */
static const char *heard(void)
{
    static char text[2u * PROTO_OUT];
    size_t      n, k = 0u;
    const char *s;
    while (Reads && (s = proto_output(&P, &n), n > 0u)) {
        if (n > sizeof(text) - 1u - k) { n = sizeof(text) - 1u - k; }
        memcpy(&text[k], s, n);
        k += n;
        proto_sent(&P, n);
    }
    text[(k > 0u) ? (k - 1u) : 0u] = '\0';
    for (char *c = text; *c != '\0'; c++) { if (*c == '\n') { *c = '|'; } }
    return text;
}

static const char *say(const char *s)
{
    (void)heard();
    for (; *s != '\0'; s++) { proto_feed(&P, *s, Now); }
    proto_feed(&P, '\n', Now);
    return heard();
}

/* an answer with the time: OK SET <now> */
static const char *set(const char *s)
{
    static char want[40];
    (void)snprintf(want, sizeof(want), "OK SET %llu", (unsigned long long)Now);
    return (strcmp(say(s), want) == 0) ? "OK SET" : heard();
}
#define SET(line) do { Checks++; if (strcmp(set(line), "OK SET") != 0) { Fails++; printf("FAIL %s:%d %s\n", __func__, __LINE__, line); } } while (0)

static const char *run_us(uint32_t us)
{
    for (uint64_t end = Now + us; Now < end;) { Now += 50u; proto_poll(&P, Now); }
    return heard();
}

static void start(void)
{
    memset(Pin, 0, sizeof(Pin));
    Now = 1000000u;
    lin_init(&L, &NoWire, NULL);
    proto_init(&P, &L, "SIM", "0", NULL, NULL);
    io_init(&Io, &Test_Pins);
    proto_use_io(&P, &Io);
    SAY("PIN 8 DO 0", "ERR PIN STATE");
    SAY("HELLO 2 x", "WELCOME 2 SIM 0");
}

static void test_outputs(void)
{
    start();
    SAY("SET 8 1", "ERR SET STATE");
    SAY("PIN 8 DO 1", "OK PIN");
    CHECK((Pin[8].mode == 'o') && (Pin[8].value == 1u));
    SET("SET 8 0");
    CHECK(Pin[8].value == 0u);
    SAY("SET 8 2", "ERR SET RANGE");
    SAY("SET 9 1", "ERR SET UNKNOWN");
    SAY("SET 99 1", "ERR SET UNKNOWN");
    SAY("PIN 2 PWM 0 1000", "OK PIN");
    SET("SET 2 2550");
    CHECK((Pin[2].mode == 'p') && (Pin[2].value == 2550u) && (Pin[2].hz == 1000u));
    SAY("SET 2 10001", "ERR SET RANGE");
    SAY("PIN 8 OFF", "OK PIN");
    CHECK(Pin[8].mode == 'z');
    SAY("SET 8 1", "ERR SET UNKNOWN");
}

static void test_bad_lines(void)
{
    start();
    static const char *const syntax[] = { "PIN 8 DO", "PIN 8 DO x", "PIN 8 DO 0 1", "PIN x OFF", "PIN 8 OFF 1", "PIN 8 DI", "PIN 8 DI DOWN",
        "PIN 8 PWM 0", "PIN 8 WHAT 1", "PIN 26 AI" };
    static const char *const range[] = { "PIN 4 DO 0", "PIN 5 DI UP", "PIN 6 OFF", "PIN 23 DO 0", "PIN 25 DI UP", "PIN 29 AI 10", "PIN 31 OFF",
        "PIN 8 AI 10", "PIN 26 AI 0", "PIN 26 AI 60001", "PIN 30 DO 0", "PIN 8 DO 2", "PIN 8 PWM 10001 100", "PIN 8 PWM 0 9", "PIN 8 PWM 0 100001" };
    for (size_t i = 0u; i < sizeof(syntax) / sizeof(syntax[0]); i++) { SAY(syntax[i], "ERR PIN SYNTAX"); }
    for (size_t i = 0u; i < sizeof(range) / sizeof(range[0]); i++) { SAY(range[i], "ERR PIN RANGE"); }
    SAY("TIME", "TIME -");
    for (unsigned i = 0u; i < IO_PINS; i++) { CHECK(Pin[i].mode == 0); }         /* nothing was touched */
}

static void test_pwm_slices(void)
{
    start();
    SAY("PIN 8 PWM 0 1000", "OK PIN");
    SAY("PIN 9 PWM 0 2000", "ERR PIN BUSY");         /* same slice, other frequency */
    SAY("PIN 9 PWM 0 1000", "OK PIN");
    SAY("PIN 10 PWM 0 2000", "OK PIN");
    SAY("PIN 2 PWM 0 50", "OK PIN");
    SAY("PIN 18 PWM 0 50", "ERR PIN BUSY");          /* the same output as GP2 */
    SAY("PIN 19 PWM 0 50", "OK PIN");
    SAY("PIN 2 PWM 0 50", "OK PIN");
    static const uint32_t hz[] = { 10u, 50u, 333u, 1000u, 20000u, 99999u, 100000u };
    for (size_t i = 0u; i < sizeof(hz) / sizeof(hz[0]); i++) {
        uint32_t d, top;
        io_pwm_calc(150000000u, hz[i], &d, &top);
        double is = 150e6 * 16.0 / d / (top + 1.0);
        CHECK((d >= 16u) && (d < 4096u) && (top <= 65534u) && (is > hz[i] * 0.999) && (is < hz[i] * 1.001));
        CHECK(top >= 1000u);                         /* steps of 0.1 % or finer */
    }
}

static void test_inputs(void)
{
    start();
    SAY("PIN 8 DO 0", "OK PIN");
    SAY("PIN 16 DI UP", "OK PIN");
    CHECK(strcmp(run_us(5000u), "IN 1000050 16 0") == 0);        /* the first level at once, then only changes */
    SAY("PIN 17 DI UP", "OK PIN");
    CHECK(strcmp(run_us(5000u), "IN 1005050 17 1") == 0);        /* open: the pull-up */
    (void)say("SET 8 1");
    CHECK(strcmp(run_us(5000u), "IN 1010050 16 1") == 0);
    int  n = 0;
    char last = '?';
    for (unsigned i = 0u; i < 1000u; i++) {                      /* 100 ms of 5 kHz: at most one report per ms */
        Pin[8].value ^= 1u;
        for (const char *s = run_us(100u); *s != '\0'; s++) { n += (*s == 'I'); last = *s; }
    }
    CHECK((n >= 45) && (n <= 101));
    Pin[8].value = (last == '1') ? 0u : 1u;
    const char *s = run_us(2000u);
    CHECK((*s == 'I') && (s[strlen(s) - 1u] == (char)('0' + Pin[8].value)));     /* the last level always arrives */
}

static void test_analog(void)
{
    start();
    SAY("PIN 2 PWM 5000 1000", "OK PIN");
    SAY("PIN 26 AI 10", "OK PIN");
    SAY("PIN 30 AI 1000", "OK PIN");
    const char *s = run_us(100000u);
    CHECK(strstr(s, " 30 706") != NULL);
    int n = 0;
    for (const char *p = s; (p = strstr(p, " 26 1650")) != NULL; p++) { n++; }
    CHECK((n >= 10) && (n <= 11));
}

/* a port that catches changes, as the interrupt of the chip does */
static struct { uint8_t pin; bool level; uint64_t ts; } Caught[1000];
static size_t CaughtN, CaughtAt;
static uint32_t Mv = IO_NO_VALUE;
static bool edge(uint8_t *pin, bool *level, uint64_t *ts)
{
    if (CaughtAt == CaughtN) { return false; }
    *pin = Caught[CaughtAt].pin; *level = Caught[CaughtAt].level; *ts = Caught[CaughtAt++].ts;
    return true;
}
static void caught(bool level, uint64_t ts) { Caught[CaughtN].pin = 16u; Caught[CaughtN].level = level; Caught[CaughtN++].ts = ts; }
static uint32_t mv_later(uint8_t p) { (void)p; return Mv; }

static void test_caught_edges(void)
{
    io_port_t port = Test_Pins;
    port.edge = edge;
    port.mv   = mv_later;
    CaughtN = CaughtAt = 0u;
    start();
    io_init(&Io, &port);
    SAY("PIN 8 DO 0", "OK PIN");
    SAY("PIN 16 DI NONE", "OK PIN");
    CHECK(strcmp(run_us(50u), "IN 1000050 16 0") == 0);
    caught(true, 1000060u); caught(false, 1000063u);             /* 3 us, long over: with its own times */
    caught(true, 1000070u); caught(true, 1000071u);              /* one was missed: no second 1 */
    Pin[8].value = 1u;
    CHECK(strcmp(run_us(100u), "IN 1000060 16 1|IN 1000063 16 0|IN 1000070 16 1") == 0);
    Pin[8].value = 0u;                                           /* nobody has caught this one */
    CHECK(strcmp(run_us(5000u), "IN 1001100 16 0") == 0);
    /* 100 kHz for 5 ms: a burst, then only what is allowed, and the right level at the end */
    CaughtN = CaughtAt = 0u;
    for (uint32_t i = 0u; i < 999u; i++) { caught((i % 2u) == 0u, Now + 5u * i); }
    Pin[8].value = 1u;
    const char *s = run_us(20000u);
    int n = 0;
    for (const char *p = s; *p != '\0'; p++) { n += (*p == 'I'); }
    CHECK((n >= 200) && (n <= 215));
    CHECK(s[strlen(s) - 1u] == '1');
    /* an analog input that has nothing yet waits for it */
    SAY("PIN 26 AI 10", "OK PIN");
    CHECK(strcmp(run_us(3000u), "") == 0);
    Mv = 1234u;
    CHECK(strstr(run_us(50u), " 26 1234") != NULL);
}

static void test_jobs(void)
{
    start();
    SAY("PIN 8 DO 0", "OK PIN");         /* wired to 16 */
    SAY("PIN 9 DO 0", "OK PIN");
    SAY("PIN 16 DI UP", "OK PIN");
    (void)run_us(100u);
    /* a pulse of 2 ms that begins 1 ms later */
    SAY("JOB 1 START 1 0", "OK JOB");
    SAY("GO 1", "ERR GO STATE");                                 /* no steps */
    SAY("STEP 1 1000 9 1", "OK STEP");
    SAY("STEP 1 3000 9 0", "OK STEP");
    SAY("STEP 1 2000 9 0", "ERR STEP RANGE");                    /* backwards */
    SAY("STEP 1 4000 9 2", "ERR STEP RANGE");
    SAY("STEP 1 4000 16 1", "ERR STEP UNKNOWN");                 /* an input */
    SAY("STEP 2 0 9 1", "ERR STEP STATE");
    SAY("GO 1", "OK GO");
    SAY("STEP 1 4000 9 1", "ERR STEP STATE");
    CHECK(strcmp(run_us(5000u), "OUT 1001100 9 1|OUT 1003100 9 0|DONE 1003100 1 1") == 0);
    SAY("GO 1", "ERR GO STATE");                                 /* it is over */
    /* an answer: 500 us after 16 goes up, twice */
    SAY("JOB 2 RISE 16 2", "OK JOB");
    SAY("STEP 2 500 9 1", "OK STEP");
    SAY("STEP 2 700 9 0", "OK STEP");
    SAY("GO 2", "OK GO");
    CHECK(strcmp(run_us(2000u), "") == 0);
    uint64_t t = Now;
    char want[200];
    for (int i = 0; i < 3; i++) {
        t = Now + 50u;
        SET("SET 8 1");
        const char *s = run_us(1500u);
        (void)snprintf(want, sizeof(want), "OUT %llu 9 1", (unsigned long long)(t + 500u));
        CHECK((strstr(s, want) != NULL) == (i < 2));
        (void)snprintf(want, sizeof(want), "DONE %llu 2 2", (unsigned long long)(t + 700u));
        CHECK((strstr(s, want) != NULL) == (i == 1));
        SET("SET 8 0");
        CHECK(strstr(run_us(1500u), "OUT") == NULL);             /* falling: not its business */
    }
    /* for ever, until it is switched off; a pin with another use ends it as well */
    SAY("JOB 3 START 0 50", "ERR JOB RANGE");
    SAY("JOB 3 START 0 1000", "OK JOB");
    SAY("STEP 3 0 9 1", "OK STEP");
    SAY("STEP 3 1000 9 0", "ERR STEP RANGE");                    /* not within the period */
    SAY("STEP 3 250 9 0", "OK STEP");
    SAY("GO 3", "OK GO");
    int n = 0;
    for (const char *p = run_us(10000u); (p = strstr(p, " 9 1")) != NULL; p++) { n++; }
    CHECK((n >= 9) && (n <= 11));
    SAY("JOB 3 OFF", "OK JOB");
    (void)run_us(100u);
    CHECK(strcmp(run_us(5000u), "") == 0);
    SAY("JOB 3 START 0 1000", "OK JOB");
    SAY("STEP 3 0 9 1", "OK STEP");
    (void)say("GO 3");
    SAY("PIN 9 DO 0", "OK PIN");
    (void)run_us(100u);
    CHECK((strstr(run_us(5000u), " 9 1") == NULL) && (Pin[9].value == 0u));
    /* the PC is gone: nothing goes on */
    SAY("JOB 4 START 0 1000", "OK JOB");
    SAY("STEP 4 0 9 1", "OK STEP");
    SAY("STEP 4 500 9 0", "OK STEP");
    (void)say("GO 4");
    (void)run_us(2100000u);
    CHECK(Pin[9].value == 0u);
    SAY("JOB 1 START 1 0", "ERR JOB STATE");
    SAY("JOB 17 OFF", "ERR JOB RANGE");
    SAY("JOB 1 WHAT 1 0", "ERR JOB SYNTAX");
    SAY("JOB 0 OFF", "ERR JOB SYNTAX");
    /* fast: not everything is told, but the end is right */
    start();
    SAY("PIN 9 DO 0", "OK PIN");
    SAY("JOB 1 START 5001 100", "OK JOB");
    SAY("STEP 1 0 9 0", "OK STEP");
    SAY("STEP 1 50 9 1", "OK STEP");
    (void)say("GO 1");
    const char *s = NULL;
    n = 0;
    for (int i = 0; i < 30; i++) {
        P.last_line = Now;
        s = run_us(20000u);
        for (const char *p = s; (p = strstr(p, "OUT")) != NULL; p++) { n++; }
    }
    CHECK((n >= 1000) && (n < 1900));
    CHECK((Pin[9].value == 1u) && (Io.pin[9].said == 1u));
}

static void test_pc_goes_away(void)
{
    start();
    SAY("PIN 8 DO 1", "OK PIN");
    SAY("PIN 2 PWM 500 1000", "OK PIN");
    SAY("PIN 16 DI UP", "OK PIN");
    SET("SET 8 0");
    SET("SET 2 9000");
    SAY("TIME", "TIME 1000000");
    (void)run_us(1900000u);
    CHECK((Pin[8].value == 0u) && (Pin[2].value == 9000u));
    (void)run_us(200000u);
    CHECK((Pin[8].value == 1u) && (Pin[2].value == 500u) && (Pin[8].mode == 'o') && (Pin[16].mode == 'z'));
    SAY("TIME", "TIME -");
    SAY("SET 8 0", "ERR SET STATE");
    SAY("PIN 8 DO 1", "OK PIN");
    SET("SET 8 0");
    proto_disconnect(&P);
    CHECK(Pin[8].value == 1u);
    SAY("HELLO 2 x", "WELCOME 2 SIM 0");
    SAY("PIN 8 DO 0", "OK PIN");
    SET("SET 8 1");
    SAY("HELLO 2 y", "WELCOME 2 SIM 0");
    CHECK(Pin[8].value == 0u);
    SAY("CLOSE", "ERR CLOSE STATE");                             /* the pins do not need the LIN channel */
}

/* USB and Wi-Fi: two programs, one set of pins */
static void test_two_programs(void)
{
    static proto_t q;
    size_t         n;
    start();
    proto_init(&q, &L, "SIM", "0", NULL, NULL);
    proto_use_io(&q, &Io);
#define OTHER(line, reply) do { for (const char *c = line "\n"; *c != '\0'; c++) { proto_feed(&q, *c, Now); } \
    const char *s = proto_output(&q, &n); CHECK((n == strlen(reply) + 1u) && (memcmp(s, reply, n - 1u) == 0)); proto_sent(&q, n); } while (0)
    SAY("PIN 8 DO 0", "OK PIN");
    SAY("PIN 16 DI UP", "OK PIN");
    SET("SET 8 1");
    OTHER("HELLO 2 b", "WELCOME 2 SIM 0");
    OTHER("PIN 8 DO 0", "ERR PIN BUSY");
    OTHER("PIN 9 OFF", "ERR PIN BUSY");
    OTHER("SET 8 0", "ERR SET STATE");
    OTHER("TIME", "TIME -");
    proto_poll(&q, Now);
    (void)proto_output(&q, &n);
    CHECK(n == 0u);                                              /* no events for it */
    proto_disconnect(&q);
    CHECK(Pin[8].value == 1u);
    SAY("OPEN 19200 MON", "OK OPEN");                            /* LIN here, the pins there */
    OTHER("HELLO 2 b", "WELCOME 2 SIM 0");
    SAY("HELLO 2 x", "WELCOME 2 SIM 0");
    CHECK(Pin[8].value == 0u);
    SAY("OPEN 19200 MON", "OK OPEN");
    OTHER("PIN 8 DO 0", "OK PIN");
    OTHER("SET 8 1", "OK SET 1000000");
    SAY("PIN 9 DO 0", "ERR PIN BUSY");
    SAY("CLOSE", "OK CLOSE");
    CHECK(Pin[8].value == 1u);
}

static void test_pc_does_not_read(void)
{
    start();
    SAY("PIN 8 DO 0", "OK PIN");
    SAY("PIN 16 DI UP", "OK PIN");
    SAY("PIN 26 AI 1", "OK PIN");
    Reads = false;
    for (int i = 0; i < 60; i++) { P.last_line = Now; (void)run_us(100000u); }
    CHECK(proto_ready(&P));                                      /* room for an answer is left */
    Pin[8].value = 1u;
    (void)run_us(5000u);
    Reads = true;
    (void)heard();
    CHECK(strstr(run_us(5000u), " 16 1") != NULL);
}

/* ------------------------------ handlers of scripts ------------------------------ */
static uint8_t Code[600];
static size_t  CodeN;
static void op(uint8_t o)                          { Code[CodeN++] = o; }
static void op1(uint8_t o, uint8_t a)              { op(o); op(a); }
static void op2(uint8_t o, uint8_t a, uint8_t b)   { op(o); op(a); op(b); }
static void op16(uint8_t o, size_t a)              { op2(o, (uint8_t)a, (uint8_t)(a >> 8)); }
static void num(double v)                          { op(OP_NUM); memcpy(&Code[CodeN], &v, 8u); CodeN += 8u; }

static const char *hex(const void *data, size_t n)
{
    static char t[300];
    for (size_t i = 0u; i < n; i++) { (void)sprintf(&t[2u * i], "%02X", ((const uint8_t *)data)[i]); }
    return t;
}
static void load(void)
{
    char s[340];
    for (size_t i = 0u; i < CodeN; i += 100u) {
        (void)snprintf(s, sizeof(s), "PROG CODE %u %s", (unsigned)i, hex(&Code[i], (CodeN - i > 100u) ? 100u : (CodeN - i)));
        SAY(s, "OK PROG");
    }
}
static void go(unsigned globals)
{
    char s[60];
    (void)snprintf(s, sizeof(s), "PROG GO %u %u", (unsigned)CodeN, globals);
    SAY(s, "OK PROG");
}
static double value(const char *s) { double v; uint8_t b[8]; unsigned x; for (int i = 0; i < 8; i++) { (void)sscanf(&s[2 * i], "%2x", &x); b[i] = (uint8_t)x; } memcpy(&v, b, 8u); return v; }

static void test_program(void)
{
    char want[200];
    start();
    SAY("PROG CODE 0 00", "ERR PROG STATE");                     /* nobody has asked for it */
    SAY("PIN 8 DO 0", "OK PIN");         /* wired to 16 */
    SAY("PIN 9 DO 0", "OK PIN");
    SAY("PIN 16 DI UP", "OK PIN");
    (void)run_us(2000u);
    SAY("PROG OFF", "OK PROG");
    SAY("PROG CODE 0 0", "ERR PROG SYNTAX");
    SAY("PROG CODE 16384 00", "ERR PROG RANGE");
    SAY("PROG CODE 0 0G", "ERR PROG SYNTAX");
    SAY("PROG VAR 128 0000000000000000", "ERR PROG RANGE");
    SAY("PROG VAR 1 00", "ERR PROG SYNTAX");
    SAY("PROG HOOK 31 0", "ERR PROG RANGE");
    SAY("PROG HOOK 128 0", "ERR PROG RANGE");
    SAY("PROG SEEN 64 00", "ERR PROG RANGE");
    SAY("PROG SEEN 1 001122334455667788", "ERR PROG SYNTAX");
    SAY("PROG GO 1 129", "ERR PROG RANGE");
    SAY("PROG FLY 1 1", "ERR PROG SYNTAX");
    /* on 16: line 7; g1 += 1; set(9, arg); if arg: timer(later, 2 ms, once); say 5, g1        later: set(9, 0) */
    CodeN = 0u;
    op2(OP_ENTER, 1u, 1u);
    op16(OP_LINE, 7u);
    op1(OP_GLD, 1u); num(1.0); op(OP_ADD); op1(OP_GST, 1u);
    op1(OP_LLD, 0u); op2(OP_SET, 9u, 0u);
    op1(OP_LLD, 0u);
    size_t jump = CodeN; op16(OP_JZ, 0u);
    num(2.0); num(0.0);
    size_t timer = CodeN; op16(OP_TIMER, 0u); op(OP_POP);
    Code[jump + 1u] = (uint8_t)CodeN; Code[jump + 2u] = 0u;
    op1(OP_GLD, 1u); op16(OP_SAY, 5u); op(1u);
    op(OP_END);
    Code[timer + 1u] = (uint8_t)CodeN; Code[timer + 2u] = 0u;
    op2(OP_ENTER, 0u, 0u); num(0.0); op2(OP_SET, 9u, 0u); op(OP_END);
    load();
    SAY("PROG VAR 1 000000000000F03F", "OK PROG");               /* 1.0 */
    SAY("PROG HOOK 16 0", "OK PROG");
    go(2u);
    SAY("PROG CODE 0 00", "ERR PROG STATE");
    SAY("PROG VAR 1 0000000000000000", "ERR PROG STATE");
    SAY("PROG VAR 0 0000000000000000", "OK PROG");
    CHECK(strcmp(run_us(3000u), "") == 0);
    SET("SET 8 1");
    uint64_t t = Now + 50u;
    const char *s = run_us(5000u);
    (void)snprintf(want, sizeof(want), "OUT %llu 9 1|", (unsigned long long)t);
    CHECK(strstr(s, want) != NULL);
    (void)snprintf(want, sizeof(want), "OUT %llu 9 0", (unsigned long long)(t + 2000u));       /* from the event on */
    CHECK(strstr(s, want) != NULL);
    (void)snprintf(want, sizeof(want), "SAY %llu 5 ", (unsigned long long)t);
    const char *a = strstr(s, want);
    CHECK((a != NULL) && (value(a + strlen(want)) == 2.0));
    a = strstr(s, "VAR ");
    CHECK((a != NULL) && (strstr(a, " 1 0000000000000040") != NULL));
    /* another use of a pin ends it, so does the PC that goes away */
    SAY("PIN 9 DO 0", "OK PIN");
    SET("SET 8 0");
    CHECK(strstr(run_us(3000u), "SAY") == NULL);
    SAY("PROG HOOK 16 0", "OK PROG");
    go(2u);
    CHECK(Io.vm.on);
    (void)run_us(2500000u);
    CHECK(!Io.vm.on);
    /* a loop without end */
    SAY("PIN 16 DI UP", "OK PIN");
    SAY("PIN 8 DO 0", "OK PIN");
    (void)run_us(2000u);
    CodeN = 0u; op16(OP_LINE, 300u); op16(OP_JMP, 0u);
    load();
    SAY("PROG HOOK 16 0", "OK PROG");
    go(1u);
    SET("SET 8 1");
    CHECK((a = strstr(run_us(100u), "FAIL ")) != NULL);
    CHECK((a != NULL) && (strstr(a, " 300 0000000000000840") != NULL));      /* 3: VM_LONG */
}

/* a whole good frame of another node */
static void frame(uint8_t id, const uint8_t *data, uint8_t len)
{
    Now += 5000u;
    lin_rx(&L, 0u, true, true, Now);
    lin_rx(&L, 0x55u, false, false, Now);
    lin_rx(&L, lin_pid(id), false, false, Now);
    for (uint8_t i = 0u; i < len; i++) { lin_rx(&L, data[i], false, false, Now); }
    lin_rx(&L, lin_checksum(lin_pid(id), true, data, len), false, false, Now);
}

static void test_program_lin(void)
{
    start();                                                     /* no pin at all */
    SAY("OPEN 19200 SLAVE", "OK OPEN");
    SAY("FRAME 10 2 E", "OK FRAME");
    SAY("FRAME 20 2 E", "OK FRAME");
    SAY("FRAME 21 1 E", "OK FRAME");
    SAY("PUB 20 FFFF", "OK PUB");
    SAY("PROG OFF", "OK PROG");
    SAY("PROG SEEN 33 07", "OK PROG");
    /* on 10: 20 = { FF with bits 0 to 3 = last byte of 21, signed 8 bits: bits 4 to 7 of it - 9 }; send */
    CodeN = 0u;
    op2(OP_ENTER, 0u, 0u);
    op2(OP_SIG, 0x21u, 0u); op(4u);
    op2(OP_SIG, 255u, 4u); op(4u); num(9.0); op(OP_SUB);
    op2(OP_FRAME, 0x20u, 2u); for (int i = 0; i < 8; i++) { op(0xFFu); }
    op2(OP_PUT, 8u, 8u); op2(OP_PUT, 0u, 4u);
    op1(OP_SEND, 3u); op(OP_POP);
    num(-1.0); op(OP_BYTE); op1(OP_GST, 1u);
    op1(OP_MSG, 0u); op1(OP_MSG, 1u); op16(OP_SAY, 0u); op(2u);
    op(OP_END);
    load();
    SAY("PROG HOOK 80 0", "OK PROG");
    SAY("PROG VAR 1 0000000000000000", "OK PROG");
    go(2u);
    frame(0x10u, (const uint8_t[]){ 0x40u, 0x11u }, 2u);
    const char *s = run_us(1000u), *a = strstr(s, " 800 F7FB");
    CHECK((L.frame[0x20].data[0] == 0xF7u) && (L.frame[0x20].data[1] == 0xFBu));     /* 4 - 9 = -5 */
    CHECK(strstr(s, "PUB ") != NULL);
    CHECK(strstr(s, " 800 F7FBFFFFFFFFFFFF") != NULL);           /* 0x320: 3 sends 20 */
    CHECK(strstr(s, " 1 0000000000003140") != NULL);             /* 0x11 */
    CHECK(((a = strstr(s, "SAY ")) != NULL) && ((a = strstr(a, " 0 ")) != NULL) && (value(a + 3) == 16.0) && (value(a + 20) == 2.0));
    frame(0x10u, (const uint8_t[]){ 0x40u, 0x12u }, 2u);         /* the same answer: no news for the PC */
    CHECK(strstr(run_us(1000u), "PUB") == NULL);
    frame(0x21u, (const uint8_t[]){ 0x05u }, 1u);                /* no handler, but the next one sees it */
    CHECK(strstr(run_us(1000u), "SAY") == NULL);
    frame(0x10u, (const uint8_t[]){ 0xF0u, 0u }, 2u);
    (void)run_us(1000u);
    CHECK((L.frame[0x20].data[0] == 0xF5u) && (L.frame[0x20].data[1] == 0x06u));
    /* a frame that is not ours */
    SAY("UNPUB 20", "OK UNPUB");
    frame(0x10u, (const uint8_t[]){ 0xF0u, 0u }, 2u);
    CHECK(((a = strstr(run_us(1000u), "FAIL ")) != NULL) && (strstr(a, " 0 0000000000002640") != NULL));     /* 11: VM_SEND */
    CHECK(!L.frame[0x20].pub);
    (void)run_us(2500000u);
    CHECK(!Io.vm.on && !Io.on && !L.open);
}

/* nonsense must not do any harm; this is worth most with -fsanitize=address,undefined */
static void test_nonsense(void)
{
    srand(1);
    for (int k = 0; k < 20000; k++) {
        start();
        io_setup(&Io, 8u, IO_DO, 0u, 0u, Now); io_setup(&Io, 2u, IO_PWM, 0u, 1000u, Now); io_setup(&Io, 16u, IO_DI, 0u, 1u, Now);
        io_setup(&Io, 26u, IO_AI, 0u, 1u, Now);
        Io.owner = &P;
        vm_t *m = &Io.vm;
        for (uint32_t i = 0u; i < 400u; i++) {
            m->code[i] = (uint8_t)(((rand() % 3) != 0) ? (rand() % 54) : (rand() % 256));
        }
        for (uint32_t i = 0u; i < VM_GLOBALS; i++) { m->g[i] = (rand() % 9) - 4.0; }
        m->hook[0].pin = 16u; m->hook[0].entry = (uint16_t)(rand() % 420); m->hooks = 1u;
        CHECK(vm_go(&Io, 400u, (uint32_t)(rand() % 129)));
        for (int i = 0; i < 4; i++) { Pin[8].value ^= 1u; Now += 1000u; proto_poll(&P, Now); (void)heard(); }
        CHECK(Io.on);
    }
}

int main(void)
{
    test_outputs();
    test_bad_lines();
    test_pwm_slices();
    test_inputs();
    test_analog();
    test_caught_edges();
    test_jobs();
    test_program();
    test_program_lin();
    test_nonsense();
    test_pc_goes_away();
    test_two_programs();
    test_pc_does_not_read();
    printf("%d checks, %d failures\n", Checks, Fails);
    return (Fails == 0) ? 0 : 1;
}
