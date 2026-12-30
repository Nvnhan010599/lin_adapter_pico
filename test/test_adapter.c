/* test_adapter.c - whole adapters, driven by the lines of the protocol, on a LIN bus that is simulated bit by bit */
#include "led.h"
#include "proto.h"
#include "wire.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int Checks, Fails;
#define CHECK(c) do { Checks++; if (!(c)) { Fails++; printf("FAIL %s:%d %s\n", __func__, __LINE__, #c); } } while (0)
#define CHECK_STR(a, b) do { Checks++; const char *a_ = (a), *b_ = (b); \
    if (strcmp(a_, b_) != 0) { Fails++; printf("FAIL %s:%d\n  got  \"%s\"\n  want \"%s\"\n", __func__, __LINE__, a_, b_); } } while (0)

/* ------------------------------ an adapter with its PC ------------------------------ */
typedef struct {
    lin_t       lin;
    proto_t     proto;
    wire_node_t node;
    char        text[1000000];            /* everything it said */
    size_t      n, seen;
    bool        ping;                    /* the PC is alive */
    bool        reads;                   /* and takes its data */
    uint64_t    next_ping;
} adapter_t;

static wire_t    W;
static adapter_t A, B;
static wire_node_t Ecu;                  /* a node made by hand */

static void adapter_add(adapter_t *a)
{
    memset(a, 0, sizeof(*a));
    wire_add(&W, &a->node, &a->lin, 19200u);
    lin_init(&a->lin, &Wire_Port, &a->node);
    proto_init(&a->proto, &a->lin, "SIM", "0.0", NULL, NULL);
    a->ping = a->reads = true;
}

static void adapter_poll(adapter_t *a)
{
    proto_poll(&a->proto, W.now);
    size_t n;
    const char *s;
    while (a->reads && (s = proto_output(&a->proto, &n), n > 0u)) {
        if (a->n + n < sizeof(a->text)) {
            memcpy(&a->text[a->n], s, n);
            a->n += n;
        }
        proto_sent(&a->proto, n);
    }
    a->text[a->n] = '\0';
}

static void run_us(uint64_t us)
{
    for (uint64_t end = W.now + us; W.now < end;) {
        wire_tick(&W);
        adapter_t *all[2] = { &A, &B };
        for (int i = 0; i < 2; i++) {
            if (all[i]->proto.lin == NULL) {
                continue;
            }
            if (all[i]->ping && (W.now >= all[i]->next_ping) && proto_ready(&all[i]->proto)) {
                all[i]->proto.last_line = W.now;      /* as PING does, but without its answers in the text */
                all[i]->next_ping = W.now + 500000u;
            }
            adapter_poll(all[i]);
        }
    }
}
static void run_ms(uint32_t ms) { run_us((uint64_t)ms * 1000u); }

static void say(adapter_t *a, const char *line)
{
    for (; *line != '\0'; line++) {
        proto_feed(&a->proto, *line, W.now);
    }
    proto_feed(&a->proto, '\n', W.now);
    adapter_poll(a);
}

/* the new lines since the last call, time stamps replaced by T, joined by | */
static const char *heard(adapter_t *a)
{
    static char out[8000];
    size_t n = 0u;
    while ((a->seen < a->n) && (n < sizeof(out) - 200u)) {
        char  line[200];
        char *end = strchr(&a->text[a->seen], '\n');
        size_t len = (size_t)(end - &a->text[a->seen]);
        memcpy(line, &a->text[a->seen], len);
        line[len] = '\0';
        a->seen += len + 1u;
        char *sp = strchr(line, ' ');
        bool ts  = (sp != NULL) && (sp[1] >= '0') && (sp[1] <= '9') && (strncmp(line, "WELCOME", 7) != 0) && (strncmp(line, "LOST", 4) != 0);
        if (ts) {
            char *rest = strchr(sp + 1, ' ');
            char  tail[200];
            strcpy(tail, (rest != NULL) ? rest : "");
            strcpy(sp + 1, "T");
            strcat(line, tail);
        }
        n += (size_t)sprintf(&out[n], "%s%s", (n == 0u) ? "" : "|", line);
    }
    a->seen = (n < sizeof(out) - 200u) ? a->n : a->seen;
    out[n] = '\0';
    return out;
}

#define ASK(a, line, reply) do { (void)heard(a); say(a, line); CHECK_STR(heard(a), reply); } while (0)

static void start(bool two, bool ecu)
{
    memset(&W, 0, sizeof(W));
    memset(&A, 0, sizeof(A));
    memset(&B, 0, sizeof(B));
    W.now = 1000000u;
    adapter_add(&A);
    if (two) { adapter_add(&B); }
    if (ecu) { wire_add(&W, &Ecu, NULL, 19200u); }
}

static void frames(adapter_t *a)
{
    ASK(a, "FRAME 10 2 E", "OK FRAME");
    ASK(a, "FRAME 11 1 E", "OK FRAME");
    ASK(a, "FRAME 12 1 E", "OK FRAME");
    ASK(a, "FRAME 20 2 E", "OK FRAME");
    ASK(a, "FRAME 21 4 E", "OK FRAME");
    ASK(a, "FRAME 22 1 E", "OK FRAME");
}

static void open_as(adapter_t *a, const char *role)
{
    char line[40];
    ASK(a, "HELLO 2 test", "WELCOME 2 SIM 0.0");
    sprintf(line, "OPEN 19200 %s", role);
    ASK(a, line, "OK OPEN");
    frames(a);
}

static void normal_table(adapter_t *a)
{
    ASK(a, "SLOT 1 10 10", "OK SLOT");
    ASK(a, "SLOT 1 20 10", "OK SLOT");
    ASK(a, "SLOT 1 21 10", "OK SLOT");
    ASK(a, "SLOT 1 - 10 11,12", "OK SLOT");
    ASK(a, "SLOT 1 22 10", "OK SLOT");
    ASK(a, "SLOT 2 21 10", "OK SLOT");
    ASK(a, "SLOT 2 20 10", "OK SLOT");
}

/* the node made by hand sends a header */
static void ecu_header(uint8_t pid, unsigned break_bits)
{
    Ecu.low = true;
    run_us(break_bits * 1000000u / 19200u);
    Ecu.low = false;
    run_us(60u);
    wire_send(&Ecu, 0x55u);
    wire_send(&Ecu, pid);
    run_us(20u * 1000000u / 19200u);
}

/* ------------------------------ tests ------------------------------ */
static void test_math(void)
{
    static const struct { uint8_t id, pid; } p[] = { {0x10,0x50}, {0x12,0x92}, {0x20,0x20}, {0x21,0x61}, {0x22,0xE2}, {0x3C,0x3C}, {0x3D,0x7D} };
    for (size_t i = 0u; i < sizeof(p) / sizeof(p[0]); i++) {
        CHECK(lin_pid(p[i].id) == p[i].pid);
    }
    /* LIN 2.1, 2.8.3: 0x4A + 0x55 + 0x93 + 0xE5, checksum 0xE6 */
    static const uint8_t d[] = { 0x4A, 0x55, 0x93, 0xE5 };
    CHECK(lin_checksum(0u, false, d, 4u) == 0xE6u);
}

static void test_protocol(void)
{
    start(false, false);
    ASK(&A, "OPEN 19200 MON", "ERR OPEN STATE");
    ASK(&A, "HELLO 1 x", "ERR HELLO VERSION");
    ASK(&A, "OPEN 19200 MON", "ERR OPEN STATE");
    ASK(&A, "HELLO 2 CANStudio\r", "WELCOME 2 SIM 0.0");
    ASK(&A, "PING", "PONG -");
    ASK(&A, "", "");
    ASK(&A, "\r", "");
    ASK(&A, "PUB 10 00", "ERR PUB STATE");
    ASK(&A, "FRAME 10 2 E", "ERR FRAME STATE");
    ASK(&A, "RUN 1", "ERR RUN STATE");
    ASK(&A, "CLOSE", "ERR CLOSE STATE");
    ASK(&A, "OPEN 19200 BOSS", "ERR OPEN SYNTAX");
    ASK(&A, "OPEN 999 MON", "ERR OPEN RANGE");
    ASK(&A, "OPEN 20001 MON", "ERR OPEN RANGE");
    ASK(&A, "OPEN 19200 MASTER", "OK OPEN");
    ASK(&A, "FRAME 10 2 E", "OK FRAME");
    ASK(&A, "FRAME 40 2 E", "ERR FRAME RANGE");
    ASK(&A, "FRAME 10 0 E", "ERR FRAME RANGE");
    ASK(&A, "FRAME 10 9 E", "ERR FRAME RANGE");
    ASK(&A, "FRAME 10 256 E", "ERR FRAME RANGE");
    ASK(&A, "FRAME 1 2 E", "ERR FRAME SYNTAX");
    ASK(&A, "FRAME 10 2 X", "ERR FRAME SYNTAX");
    ASK(&A, "FRAME 10 2", "ERR FRAME SYNTAX");
    ASK(&A, "FRAME 10 2 E ", "ERR FRAME SYNTAX");
    ASK(&A, "FRAME  10 2 E", "ERR FRAME SYNTAX");
    ASK(&A, "FRAME 10 2 E 1 2 3", "ERR FRAME SYNTAX");
    ASK(&A, "PUB 10 80F0", "OK PUB");
    ASK(&A, "PUB 10 80", "ERR PUB RANGE");
    ASK(&A, "PUB 10 80F01", "ERR PUB SYNTAX");
    ASK(&A, "PUB 10 80G0", "ERR PUB SYNTAX");
    ASK(&A, "PUB 10 001122334455667788", "ERR PUB SYNTAX");
    ASK(&A, "PUB 11 80", "ERR PUB UNKNOWN");
    ASK(&A, "FRAME 10 3 E", "OK FRAME");                 /* the data has the wrong length now */
    ASK(&A, "UNPUB 10", "ERR UNPUB UNKNOWN");
    ASK(&A, "FRAME 10 2 E", "OK FRAME");
    ASK(&A, "PUB 10 80F0", "OK PUB");
    ASK(&A, "UNPUB 10", "OK UNPUB");
    ASK(&A, "UNPUB 10", "ERR UNPUB UNKNOWN");
    ASK(&A, "ONCE 10", "ERR ONCE UNKNOWN");
    ASK(&A, "SLOT 0 10 10", "ERR SLOT RANGE");
    ASK(&A, "SLOT 9 10 10", "ERR SLOT RANGE");
    ASK(&A, "SLOT 1 FF 10", "ERR SLOT RANGE");
    ASK(&A, "SLOT 1 11 10", "ERR SLOT UNKNOWN");
    ASK(&A, "SLOT 1 10 4.6", "ERR SLOT RANGE");        /* 1.4 x 64 bits = 4.67 ms */
    ASK(&A, "SLOT 1 10 4.7", "OK SLOT");
    ASK(&A, "SLOT 1 10 7.55", "ERR SLOT SYNTAX");
    ASK(&A, "SLOT 1 10 7.", "ERR SLOT SYNTAX");
    ASK(&A, "SLOT 1 10 .5", "ERR SLOT SYNTAX");
    ASK(&A, "SLOT 1 10 60001", "ERR SLOT RANGE");
    ASK(&A, "SLOT 1 10 10 10", "ERR SLOT SYNTAX");
    ASK(&A, "SLOT 1 - 10 10,", "ERR SLOT SYNTAX");
    ASK(&A, "SLOT 1 - 10 ,10", "ERR SLOT SYNTAX");
    ASK(&A, "SLOT 1 - 10 10,1", "ERR SLOT SYNTAX");
    ASK(&A, "SLOT 1 - 10 10,40", "ERR SLOT RANGE");
    ASK(&A, "SLOT 1 - 10 10,11", "ERR SLOT UNKNOWN");
    ASK(&A, "SLOT 1 - 4.6 10", "ERR SLOT RANGE");
    ASK(&A, "SLOT 1 - 10 10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10", "ERR SLOT FULL");
    ASK(&A, "SLOT 1 - 10 10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10", "OK SLOT");
    ASK(&A, "SLOT 1 - 0", "ERR SLOT RANGE");
    ASK(&A, "SLOT 1 3C 9", "ERR SLOT RANGE");          /* 9.04 ms */
    ASK(&A, "SLOT 1 3C 9.1", "OK SLOT");
    ASK(&A, "RUN 2", "ERR RUN UNKNOWN");
    ASK(&A, "RUN 9", "ERR RUN RANGE");
    ASK(&A, "CLEAR 1", "OK CLEAR");
    ASK(&A, "RUN 1", "ERR RUN UNKNOWN");
    for (int i = 0; i < 32; i++) {
        ASK(&A, "SLOT 8 - 10", "OK SLOT");
    }
    ASK(&A, "SLOT 8 - 10", "ERR SLOT FULL");
    ASK(&A, "run 1", "ERR ? SYNTAX");
    ASK(&A, "FOO", "ERR ? SYNTAX");
    char longest[300];
    memset(longest, 'A', sizeof(longest));
    longest[299] = '\0';
    ASK(&A, longest, "ERR ? SYNTAX");
    memcpy(longest, "PING ", 5u);
    ASK(&A, longest, "ERR PING SYNTAX");
    memcpy(longest, "HELLO 2 ", 8u);
    ASK(&A, longest, "ERR HELLO SYNTAX");
    ASK(&A, "PING", "PONG T");                           /* and it goes on */
    ASK(&A, "CLOSE", "OK CLOSE");
    ASK(&A, "PING", "PONG -");
    ASK(&A, "OPEN 19200 MON", "OK OPEN");
    ASK(&A, "FRAME 10 2 E", "OK FRAME");
    ASK(&A, "PUB 10 80F0", "ERR PUB ROLE");
    ASK(&A, "WAKE", "ERR WAKE ROLE");
    ASK(&A, "SLEEP", "ERR SLEEP ROLE");
    ASK(&A, "OPEN 19200 SLAVE", "OK OPEN");
    ASK(&A, "PUB 10 80F0", "ERR PUB UNKNOWN");           /* OPEN forgets everything */
    ASK(&A, "RUN 1", "ERR RUN ROLE");
    ASK(&A, "SLOT 1 - 10", "ERR SLOT ROLE");
    ASK(&A, "ONCE 10", "ERR ONCE ROLE");
}

/* two adapters: B is the master SRS, A the two seats */
static void both(void)
{
    start(true, false);
    open_as(&B, "MASTER");
    open_as(&A, "SLAVE");
    ASK(&A, "PUB 20 7FFF", "OK PUB");
    ASK(&A, "PUB 21 7FFFFFFF", "OK PUB");
    ASK(&A, "PUB 22 F8", "OK PUB");
    ASK(&B, "PUB 10 80F0", "OK PUB");
    normal_table(&B);
}

static uint64_t time_of(const adapter_t *a, const char *what, int nth)
{
    const char *s = a->text;
    for (int i = 0; i <= nth; i++) {
        s = strstr(s, what);
        if (s == NULL) { return 0u; }
        s++;
    }
    while (*(s - 1) != '\n') { s--; }
    return strtoull(strchr(s, ' '), NULL, 10);
}

static void test_schedule(void)
{
    both();
    ASK(&B, "RUN 1", "OK RUN");
    run_ms(499u);                                        /* listens first */
    CHECK_STR(heard(&A), "");
    CHECK(W.level);
    run_us(1500u);                                       /* nobody knows whether the slaves sleep: a pulse */
    CHECK(!W.level);
    run_ms(99u);
    CHECK_STR(heard(&A), "");
    (void)heard(&B);
    run_ms(52u);
    CHECK_STR(heard(&A), "RX T 10 E OK BUS 80F0|RX T 20 E OK OWN 7FFF|RX T 21 E OK OWN 7FFFFFFF|RX T 22 E OK OWN F8");
    CHECK_STR(heard(&B), "RX T 10 E OK OWN 80F0|RX T 20 E OK BUS 7FFF|RX T 21 E OK BUS 7FFFFFFF|RX T 22 E OK BUS F8");
    CHECK((time_of(&B, " 10 E", 0) >= 600000u) && (time_of(&B, " 10 E", 0) < 603000u));
    CHECK(time_of(&B, " 20 E", 0) - time_of(&B, " 10 E", 0) == 10000u);
    CHECK(time_of(&B, " 22 E", 0) - time_of(&B, " 21 E", 0) == 20000u);

    /* new data counts from the next header on */
    ASK(&A, "PUB 21 6D5EFDFF", "OK PUB");
    run_ms(50u);
    CHECK(strstr(heard(&B), "RX T 21 E OK BUS 6D5EFDFF") != NULL);

    /* sporadic */
    ASK(&B, "PUB 12 A5", "OK PUB");
    ASK(&B, "PUB 11 01", "OK PUB");
    ASK(&B, "ONCE 12", "OK ONCE");
    ASK(&B, "ONCE 11", "OK ONCE");
    ASK(&B, "ONCE 12", "OK ONCE");
    run_ms(240u);
    const char *s = heard(&A);
    CHECK(strstr(strstr(s, " 12 E") + 1, " 12 E") == NULL);
    ASK(&B, "ONCE 11", "OK ONCE");
    ASK(&B, "ONCE 12", "OK ONCE");
    ASK(&B, "UNPUB 11", "OK UNPUB");
    run_ms(100u);
    s = heard(&A);
    CHECK(strstr(s, " 12 E OK BUS A5") != NULL);
    CHECK(strstr(s, " 11 ") == NULL);
    ASK(&B, "PUB 11 01", "OK PUB");
    ASK(&B, "ONCE 12", "OK ONCE");
    ASK(&B, "ONCE 11", "OK ONCE");
    run_ms(200u);
    s = heard(&A);
    CHECK((strstr(s, " 11 E") != NULL) && (strstr(s, " 12 E") > strstr(s, " 11 E")));     /* the first of the list, not the first asked for */
    CHECK(strstr(s, "RX T 21 E OK OWN 6D5EFDFF|RX T 12 E OK BUS A5|RX T 22") != NULL);
    CHECK(strstr(s, "RX T 21 E OK OWN 6D5EFDFF|RX T 11 E OK BUS 01|RX T 22") != NULL);
    CHECK(strstr(s, "RX T 21 E OK OWN 6D5EFDFF|RX T 22") != NULL);       /* only once each */

    ASK(&B, "ONCE 10", "ERR ONCE UNKNOWN");              /* in no sporadic slot */

    /* another table, at the border of a slot */
    ASK(&B, "CLEAR 1", "ERR CLEAR STATE");
    ASK(&B, "RUN 2", "OK RUN");
    run_ms(100u);
    s = heard(&A);
    CHECK(strstr(s, "21 E OK OWN 6D5EFDFF|RX T 20 E OK OWN 7FFF|RX T 21 E OK OWN 6D5EFDFF|RX T 20") != NULL);
    ASK(&B, "RUN 0", "OK RUN");
    run_ms(20u);
    (void)heard(&A);
    run_ms(100u);
    CHECK_STR(heard(&A), "");

    /* no drift: 1000 rounds */
    ASK(&B, "RUN 1", "OK RUN");
    size_t from = B.n;
    run_ms(2000u);
    CHECK(time_of(&B, " 10 E OK", 40) - time_of(&B, " 10 E OK", 20) == 1000000u);
    int n = 0;
    for (const char *p = &B.text[from]; (p = strstr(p, " 10 E OK")) != NULL; p++) { n++; }
    CHECK(n == 40);
    CHECK(strstr(&B.text[from], "NORESP") == NULL);
}

static void test_missing_slave(void)
{
    both();
    say(&B, "RUN 1");
    run_ms(700u);
    ASK(&A, "UNPUB 21", "OK UNPUB");
    run_ms(55u);
    (void)heard(&A); (void)heard(&B);
    run_ms(100u);
    CHECK(strstr(heard(&B), "RX T 20 E OK BUS 7FFF|RX T 21 E NORESP BUS -|RX T 22 E OK BUS F8") != NULL);
    CHECK(strstr(heard(&A), "RX T 20 E OK OWN 7FFF|RX T 21 E NORESP BUS -|RX T 22 E OK OWN F8") != NULL);
}

static void test_sleep(void)
{
    both();
    say(&B, "RUN 1");
    run_ms(700u);
    (void)heard(&A); (void)heard(&B);
    ASK(&B, "FRAME 3C 2 E", "OK FRAME");                 /* the command does not depend on what the PC declares */
    ASK(&B, "SLEEP", "OK SLEEP");
    run_ms(100u);
    CHECK(strstr(heard(&B), "RX T 3C C OK OWN 00FFFFFFFFFFFFFF|ASLEEP T CMD") != NULL);
    CHECK(strstr(heard(&A), "RX T 3C C OK BUS 00FFFFFFFFFFFFFF|ASLEEP T CMD") != NULL);
    run_ms(5000u);
    CHECK_STR(heard(&A), "");                            /* silent, and no second report */
    /* the slave wakes the bus up */
    ASK(&A, "WAKE", "OK WAKE");
    run_ms(20u);
    CHECK_STR(heard(&B), "WAKEUP T");
    CHECK_STR(heard(&A), "");
    /* the master: a pulse, 100 ms, then the first header */
    ASK(&B, "SLEEP", "OK SLEEP");
    run_ms(200u);
    (void)heard(&A); (void)heard(&B);
    ASK(&B, "WAKE", "OK WAKE");
    const char *s;
    uint64_t t = W.now - B.lin.t0;
    ASK(&B, "RUN 1", "OK RUN");
    size_t from = B.n;
    run_ms(110u);
    CHECK_STR(heard(&A), "WAKEUP T|RX T 10 E OK BUS 80F0");
    uint64_t first = strtoull(strchr(&B.text[from], ' '), NULL, 10);
    CHECK((first - t >= 100000u) && (first - t < 103000u));
    ASK(&B, "WAKE", "OK WAKE");                          /* awake already: no pulse into the frames */
    (void)heard(&A);
    run_ms(100u);
    CHECK(strstr(A.text + from, "SYNC") == NULL);
    /* lines that come close together */
    ASK(&B, "SLEEP", "OK SLEEP");
    ASK(&B, "RUN 1", "OK RUN");                          /* after the command: sleep, wake up, go on */
    run_ms(150u);
    s = heard(&A);
    CHECK(strstr(s, "ASLEEP T CMD|WAKEUP T|RX T 10 E OK BUS 80F0") != NULL);
    ASK(&B, "ONCE 11", "ERR ONCE UNKNOWN");
    ASK(&B, "PUB 11 FD", "OK PUB");
    ASK(&B, "ONCE 11", "OK ONCE");
    ASK(&B, "SLEEP", "OK SLEEP");                        /* forgets the waiting frame */
    run_ms(100u);
    (void)heard(&A);
    ASK(&B, "SLEEP", "OK SLEEP");                        /* sleeps already: no header, that would wake it up */
    run_ms(50u);
    CHECK_STR(heard(&A), "");
    ASK(&B, "RUN 1", "OK RUN");
    run_ms(99u);
    CHECK_STR(heard(&A), "WAKEUP T");                    /* the slaves have 100 ms to start */
    run_ms(250u);
    s = heard(&A);
    CHECK(strncmp(s, "RX T 10", 7) == 0);
    CHECK(strstr(s, " 11 E") == NULL);
    ASK(&B, "SLEEP", "OK SLEEP");
    ASK(&B, "WAKE", "OK WAKE");                          /* in time: it does not go out */
    run_ms(100u);
    CHECK(strstr(heard(&A), "ASLEEP") == NULL);
    ASK(&B, "RUN 1", "OK RUN");
    run_ms(100u);
    ASK(&B, "SLEEP", "OK SLEEP");
    for (int i = 0; (i < 10000) && !B.lin.sleep_frame; i++) { run_us(4u); }
    (void)heard(&A);
    ASK(&B, "WAKE", "OK WAKE");                          /* too late: it sleeps, and wakes up again */
    run_ms(50u);
    CHECK(strstr(heard(&A), "ASLEEP T CMD|WAKEUP T") != NULL);
    ASK(&B, "RUN 1", "OK RUN");
    run_ms(200u);

    /* the master stops without a word */
    ASK(&B, "RUN 0", "OK RUN");
    run_ms(50u);
    (void)heard(&A);
    run_ms(3900u);
    CHECK_STR(heard(&A), "");
    run_ms(200u);
    CHECK_STR(heard(&A), "ASLEEP T IDLE");
}

static void test_two_masters(void)
{
    both();
    ASK(&B, "WAKE", "OK WAKE");                          /* does not shorten the listening */
    say(&B, "RUN 1");
    run_ms(490u);
    CHECK(strstr(A.text, "RX") == NULL);
    run_ms(700u);
    ASK(&A, "OPEN 19200 MASTER", "OK OPEN");
    ASK(&A, "FRAME 10 2 E", "OK FRAME");
    ASK(&A, "PUB 10 1234", "OK PUB");
    ASK(&A, "FRAME 21 4 E", "OK FRAME");
    ASK(&A, "PUB 21 11223344", "OK PUB");
    ASK(&A, "SLOT 1 10 10", "OK SLOT");
    (void)heard(&A);
    say(&A, "RUN 1");
    run_ms(700u);
    CHECK(strstr(A.text, "OK RUN\nRX") != NULL || strstr(A.text, "OK RUN\nCONFLICT") != NULL);
    CHECK(strstr(heard(&A), "CONFLICT T") != NULL);      /* heard the other one while it listened */
    ASK(&A, "RUN 1", "ERR RUN BUSY");
    CHECK(strstr(B.text, "CONFLICT") == NULL);
    CHECK(strstr(B.text, " BIT ") == NULL);
    CHECK(strstr(B.text, "11223344") == NULL);
    CHECK(strstr(B.text, "1234 ") == NULL);               /* a master answers its own headers only */

    /* a second one that starts later */
    ASK(&B, "RUN 0", "OK RUN");
    run_ms(600u);
    ASK(&A, "RUN 1", "OK RUN");
    run_ms(100u);
    ASK(&A, "SLOT 1 - 1000", "OK SLOT");
    run_ms(50u);
    (void)heard(&A);
    B.lin.foreign = 0u;                                  /* it did not listen */
    ASK(&B, "RUN 2", "OK RUN");
    run_ms(300u);
    CHECK(strstr(heard(&A), "CONFLICT T") != NULL);
    CHECK(A.lin.cur == 0u);
}

static void test_errors_of_others(void)
{
    start(false, true);
    open_as(&A, "SLAVE");
    ASK(&A, "PUB 21 6D5EFDFF", "OK PUB");
    run_ms(5u);
    ecu_header(0x61u, 13u);
    run_ms(5u);
    CHECK_STR(heard(&A), "RX T 21 E OK OWN 6D5EFDFF");
    /* break, sync, PID, 4 data, checksum */
    CHECK(Ecu.logs == 8);
    CHECK(Ecu.log[0].brk && (Ecu.log[1].byte == 0x55u) && (Ecu.log[2].byte == 0x61u) && (Ecu.log[7].byte == lin_checksum(0x61u, true, (const uint8_t[]){ 0x6Du, 0x5Eu, 0xFDu, 0xFFu }, 4u)));
    uint64_t space = Ecu.log[3].at - Ecu.log[2].at - 10u * 1000000u / 19200u;
    CHECK((space >= 75u) && (space <= 100u));            /* one and a half bits after the end of the header */
    CHECK(Ecu.log[7].at - Ecu.log[3].at < 41u * 1000000u / 19200u);              /* no gaps */

    ecu_header(0x21u, 13u);                              /* parity */
    run_ms(5u);
    CHECK_STR(heard(&A), "RX T 21 - PARITY BUS -");
    Ecu.low = true;  run_us(13u * 52u);
    Ecu.low = false; run_us(60u);
    wire_send(&Ecu, 0x54u);
    run_ms(5u);
    CHECK_STR(heard(&A), "RX T - - SYNC BUS -");

    ecu_header(0x50u, 20u);                              /* a frame of the ECU */
    wire_send(&Ecu, 0x80u); wire_send(&Ecu, 0x01u); wire_send(&Ecu, lin_checksum(0x50u, true, (const uint8_t[]){ 0x80u, 0x01u }, 2u));
    run_ms(5u);
    CHECK_STR(heard(&A), "RX T 10 E OK BUS 8001");
    ecu_header(0x50u, 13u);                              /* classic checksum on an enhanced frame */
    wire_send(&Ecu, 0x80u); wire_send(&Ecu, 0x01u); wire_send(&Ecu, lin_checksum(0x50u, false, (const uint8_t[]){ 0x80u, 0x01u }, 2u));
    run_ms(5u);
    CHECK_STR(heard(&A), "RX T 10 E CHK BUS 8001");
    ecu_header(0x50u, 13u);
    wire_send(&Ecu, 0x80u);
    run_ms(5u);
    CHECK_STR(heard(&A), "RX T 10 E SHORT BUS 80");
    ecu_header(0x50u, 13u);                              /* cut off by the next header */
    wire_send(&Ecu, 0x80u);
    run_us(600u);
    ecu_header(0x61u, 13u);
    run_ms(5u);
    CHECK_STR(heard(&A), "RX T 10 E SHORT BUS 80|RX T 21 E OK OWN 6D5EFDFF");

    /* undeclared: the adapter finds out length and checksum */
    ecu_header(lin_pid(0x05u), 13u);
    const uint8_t d[] = { 1u, 2u, 3u };
    for (int i = 0; i < 3; i++) { wire_send(&Ecu, d[i]); }
    wire_send(&Ecu, lin_checksum(lin_pid(0x05u), true, d, 3u));
    run_ms(8u);
    CHECK_STR(heard(&A), "RX T 05 E OK BUS 010203");
    ecu_header(lin_pid(0x05u), 13u);
    for (int i = 0; i < 3; i++) { wire_send(&Ecu, d[i]); }
    wire_send(&Ecu, lin_checksum(0u, false, d, 3u));
    run_ms(8u);
    CHECK_STR(heard(&A), "RX T 05 C OK BUS 010203");
    ecu_header(lin_pid(0x05u), 13u);
    for (int i = 0; i < 4; i++) { wire_send(&Ecu, 7u); }
    run_ms(8u);
    CHECK_STR(heard(&A), "RX T 05 - CHK BUS 07070707");
    ecu_header(lin_pid(0x05u), 13u);
    run_ms(20u);
    CHECK_STR(heard(&A), "RX T 05 - NORESP BUS -");

    /* another node answers the same ID */
    ecu_header(0x61u, 13u);
    wire_send(&Ecu, 0x00u);
    run_ms(8u);
    const char *hit = heard(&A);
    CHECK(strncmp(hit, "RX T 21 E BIT OWN ", 18) == 0);
    ecu_header(0x61u, 13u);
    run_us(800u);
    Ecu.low = true;  run_us(104u);                       /* and a short disturbance in the second byte */
    Ecu.low = false; run_ms(8u);
    CHECK(strncmp(heard(&A), "RX T 21 E BIT OWN 6D", 20) == 0);
    ecu_header(0x61u, 13u);
    run_ms(8u);
    CHECK_STR(heard(&A), "RX T 21 E OK OWN 6D5EFDFF");   /* and it goes on */
    ecu_header(0x50u, 13u);                              /* every bit right, but no stop bit */
    wire_send(&Ecu, 0x80u); run_us(9u * 52u + 10u);
    Ecu.low = true;  run_us(45u);
    Ecu.low = false; run_us(200u);
    wire_send(&Ecu, 0x01u); wire_send(&Ecu, lin_checksum(0x50u, true, (const uint8_t[]){ 0x80u, 0x01u }, 2u));
    run_ms(8u);
    CHECK_STR(heard(&A), "RX T 10 E CHK BUS 8001");

    /* a wake-up pulse on a bus that is awake is no frame */
    Ecu.low = true;  run_us(1500u);
    Ecu.low = false; run_ms(20u);
    CHECK_STR(heard(&A), "");
}

static void test_wake_up_pulses(void)
{
    static const uint32_t us[] = { 250u, 500u, 1000u, 5000u };
    for (int i = 0; i < 4; i++) {
        start(false, true);
        open_as(&A, "MASTER");
        run_ms(4100u);
        CHECK_STR(heard(&A), "ASLEEP T IDLE");
        Ecu.low = true;  run_us(us[i]);
        Ecu.low = false; run_ms(20u);
        CHECK_STR(heard(&A), "WAKEUP T");
    }
    /* a master that starts while we sleep: its first frame counts */
    start(false, true);
    open_as(&A, "SLAVE");
    ASK(&A, "PUB 21 6D5EFDFF", "OK PUB");
    run_ms(4100u);
    (void)heard(&A);
    ecu_header(0x61u, 13u);
    run_ms(8u);
    CHECK_STR(heard(&A), "WAKEUP T|RX T 21 E OK OWN 6D5EFDFF");
}

static void test_no_bus(void)
{
    both();
    say(&B, "RUN 1");
    run_ms(700u);
    (void)heard(&B);
    B.node.connected = false;                            /* 12 V gone */
    run_ms(200u);
    const char *s = heard(&B);
    CHECK(strstr(s, "NOBUS T") != NULL);
    CHECK(strstr(strstr(s, "NOBUS T") + 1, "NOBUS") == NULL);          /* told once */
    B.node.connected = true;
    run_ms(100u);
    CHECK(strstr(heard(&B), "RX T 21 E OK BUS 7FFFFFFF") != NULL);
    W.stuck_low = true;                                  /* short to ground */
    run_ms(100u);
    CHECK(strstr(heard(&B), "NOBUS T") != NULL);
    ASK(&B, "PUB 11 FD", "OK PUB");
    ASK(&B, "ONCE 11", "OK ONCE");
    run_ms(200u);
    W.stuck_low = false;
    run_ms(100u);
    s = heard(&B);
    CHECK(strstr(s, "RX T 21 E OK BUS 7FFFFFFF") != NULL);
    CHECK(strstr(s, "RX T 11 E OK OWN FD") != NULL);     /* a sporadic frame waits until it got through */
}

static void test_pc_gone(void)
{
    both();
    say(&B, "RUN 1");
    run_ms(1000u);
    A.ping = false;
    run_ms(2100u);
    CHECK(!A.lin.open);
    (void)heard(&B);
    run_ms(100u);
    CHECK(strstr(heard(&B), "RX T 21 E NORESP BUS -") != NULL);
    ASK(&A, "PUB 21 6D5EFDFF", "ERR PUB STATE");
    A.ping = true;
    ASK(&A, "OPEN 19200 SLAVE", "OK OPEN");

    /* unplugged */
    proto_disconnect(&B.proto);
    CHECK(!B.lin.open);
    run_ms(20u);
    (void)heard(&A);
    run_ms(100u);
    CHECK_STR(heard(&A), "");
    ASK(&B, "OPEN 19200 MASTER", "ERR OPEN STATE");
}

static void test_slow_pc(void)
{
    both();
    say(&B, "RUN 1");
    run_ms(700u);
    A.reads = false;
    run_ms(160000u);
    A.reads = true;
    run_ms(100u);
    CHECK(strstr(A.text, "LOST ") != NULL);
    CHECK(strstr(B.text, "NORESP") == NULL);             /* the bus did not notice */
    /* what was read plus what was lost is what was on the bus */
    long lost = 0, got = 0, sent = 0;
    for (const char *p = A.text; (p = strstr(p, "LOST ")) != NULL; p++) { lost += strtol(p + 5, NULL, 10); }
    for (const char *p = A.text; (p = strstr(p, "RX ")) != NULL; p++)   { got++; }
    for (const char *p = B.text; (p = strstr(p, "RX ")) != NULL; p++)   { sent++; }
    CHECK(lost > 0);
    CHECK(labs(lost + got - sent) <= 1);
}

/* sending parts and rubbish at any time must not harm */
static void test_noise(void)
{
    srand(1);
    both();
    wire_add(&W, &Ecu, NULL, 19200u);
    say(&B, "RUN 1");
    run_ms(700u);
    for (int i = 0; i < 1500; i++) {
        switch (rand() % 4) {
        case 0:  Ecu.low = true; run_us((uint64_t)(rand() % 3000)); Ecu.low = false; break;
        case 1:  wire_send(&Ecu, (uint8_t)rand()); break;
        case 2:  { char s[40]; for (int k = 0; k < 39; k++) { s[k] = (char)(32 + rand() % 90); } s[rand() % 39] = '\0'; s[39] = '\0'; say(&A, s); break; }
        default: break;
        }
        run_us((uint64_t)(rand() % 20000));
    }
    Ecu.low = false;
    run_ms(300u);
    if (B.lin.cur == 0u) { say(&B, "RUN 1"); run_ms(600u); say(&B, "RUN 1"); }
    run_ms(100u);
    (void)heard(&B);
    run_ms(100u);
    CHECK(strstr(heard(&B), "RX T 20 E OK BUS 7FFF|RX T 21 E OK BUS 7FFFFFFF|RX T 22 E OK BUS F8") != NULL);
}

/* ------------------------------ the LED ------------------------------ */
/* three seconds of it, one character for 100 ms */
static const char *blinks(led_state_t state)
{
    static char s[31];
    for (unsigned i = 0u; i < 30u; i++) {
        s[i] = led_on(state, i * 100000u + 50000u) ? '#' : '.';
    }
    s[30] = '\0';
    return s;
}

static void test_led(void)
{
    CHECK_STR(blinks(LED_READY), "##...##...##...##...##...##...");
    CHECK_STR(blinks(LED_QUIET), "####################.....#####");
    CHECK_STR(blinks(LED_GOOD),  "##############################");
    CHECK_STR(blinks(LED_ERROR), "#.#.......#.#.......#.#.......");
    CHECK_STR(blinks(LED_NOBUS), "#.#.#.......#.#.#.......#.#.#.");

    start(false, true);
    CHECK(led_state(&A.lin, W.now) == LED_READY);
    open_as(&A, "MASTER");
    CHECK(led_state(&A.lin, W.now) == LED_QUIET);
    say(&A, "SLOT 1 20 10");
    say(&A, "RUN 1");
    run_ms(700u);
    CHECK(led_state(&A.lin, W.now) == LED_ERROR);        /* nobody answers */
    say(&A, "PUB 10 80F0");
    say(&A, "SLOT 1 10 10");
    run_ms(100u);
    CHECK(led_state(&A.lin, W.now) == LED_GOOD);         /* one slave is missing, the rest is fine */
    Ecu.low = true;                                      /* short to ground, for a moment */
    run_ms(30u);
    Ecu.low = false;
    run_ms(200u);
    CHECK(led_state(&A.lin, W.now) == LED_ERROR);        /* is still shown */
    run_ms(2500u);
    CHECK(led_state(&A.lin, W.now) == LED_GOOD);
    say(&A, "SLEEP");
    run_ms(1500u);
    CHECK(led_state(&A.lin, W.now) == LED_QUIET);
    Ecu.low = true;                                      /* for ever */
    say(&A, "RUN 1");
    run_ms(500u);
    CHECK(led_state(&A.lin, W.now) == LED_NOBUS);
    say(&A, "CLOSE");
    CHECK(led_state(&A.lin, W.now) == LED_READY);
}

int main(void)
{
    test_math();
    test_protocol();
    test_schedule();
    test_missing_slave();
    test_sleep();
    test_two_masters();
    test_errors_of_others();
    test_wake_up_pulses();
    test_no_bus();
    test_pc_gone();
    test_slow_pc();
    test_noise();
    test_led();
    printf("%d checks, %d failures\n", Checks, Fails);
    return (Fails == 0) ? 0 : 1;
}
