/* test_sim.c - the simulated bus of lin_adapter_sim.uf2 */
#include "proto.h"
#include "sim.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int Fails, Checks;
#define CHECK(c) do { Checks++; if (!(c)) { Fails++; printf("FAIL %s:%d %s\n%.1500s\n", __func__, __LINE__, #c, Text); } } while (0)

static lin_t    A;
static proto_t  P;
static uint64_t Now;
static char     Text[400000];            /* what the adapter has said since clear() */
static size_t   N;

static void clear(void) { N = 0u; Text[0] = '\0'; }

static void poll(void)
{
    size_t n;
    const char *s;
    proto_poll(&P, Now);
    while (s = proto_output(&P, &n), n > 0u) {
        if (N + n < sizeof(Text)) { memcpy(&Text[N], s, n); N += n; Text[N] = '\0'; }
        proto_sent(&P, n);
    }
}

static void run_ms(uint32_t ms)
{
    for (uint64_t end = Now + ms * 1000ull; Now < end;) {
        Now += 3u + (uint64_t)(rand() % 6);                      /* the loop of the chip is not quite even */
        P.last_line = Now;
        sim_step(Now);
        poll();
    }
}

static void say(const char *s)
{
    for (; *s != '\0'; s++) { proto_feed(&P, *s, Now); }
    proto_feed(&P, '\n', Now);
    poll();
}

static int count(const char *s)
{
    int n = 0;
    for (const char *p = Text; (p = strstr(p, s)) != NULL; p++) { n++; }
    return n;
}

static void start(const char *open)
{
    memset(&A, 0, sizeof(A));
    Now = 5000000u;
    lin_init(&A, &Sim_Port, NULL);
    sim_init(&A);
    proto_init(&P, &A, "SIM", "0", NULL, NULL);
    clear();
    run_ms(10u);
    say("HELLO 2 test");
    say(open);
    static const char *const f[] = { "FRAME 10 2 E", "FRAME 11 1 E", "FRAME 12 1 E", "FRAME 20 2 E", "FRAME 21 4 E", "FRAME 22 1 E" };
    for (int i = 0; i < 6; i++) { say(f[i]); }
    CHECK(count("ERR") == 0);
}

static void bad(void)
{
    static const char *const s[] = { "NORESP", "SHORT", "CHK", "BIT", "PARITY", "SYNC", "NOBUS", "CONFLICT", "LOST", "ERR" };
    for (int i = 0; i < 10; i++) { CHECK(count(s[i]) == 0); }
}

static void test_monitor(uint32_t baud, int rounds)
{
    char line[40];
    sprintf(line, "OPEN %u MON", (unsigned)baud);
    start(line);
    run_ms(1700u);
    CHECK(abs(count(" 10 E OK BUS 8") - rounds) <= 1);
    CHECK(count(" 21 E OK BUS ") >= rounds - 1);
    CHECK(count(" 22 E OK BUS F8") >= rounds - 1);
    CHECK(count(" 10 E OK BUS 80F") > 0);                        /* both latched: lamps off */
    bad();
}

static void test_slave(void)
{
    start("OPEN 19200 SLAVE");
    say("PUB 21 6D5EFDFF");
    run_ms(1000u);
    CHECK(count(" 21 E OK OWN 6D5EFDFF") > 5);
    CHECK(count(" 21 E OK BUS") == 0);
    CHECK(count(" 20 E OK BUS 7D") > 5);
    clear();
    say("PUB 21 6C5EFDFF");                                      /* the passenger opens the buckle */
    run_ms(300u);
    CHECK(count(" 10 E OK BUS 84F") > 0);                        /* the lamp goes on, */
    CHECK(count(" 11 E OK BUS FD") == 1);                        /* and the chime sounds once */
    clear();
    say("UNPUB 21");
    run_ms(300u);
    CHECK(count(" 21 E OK BUS") >= 5);
    bad();
}

static void test_master(void)
{
    start("OPEN 19200 MASTER");
    static const char *const s[] = { "PUB 10 80F0", "SLOT 1 10 10", "SLOT 1 20 10", "SLOT 1 21 10", "SLOT 1 - 10 11,12", "SLOT 1 22 10" };
    for (int i = 0; i < 6; i++) { say(s[i]); }
    clear();
    run_ms(200u);
    CHECK(count("RX") == 0);
    say("RUN 1");
    run_ms(1450u);                                               /* 0.4 s listening and waking up, then 50 ms for a round */
    CHECK((count(" 10 E OK OWN 80F0") >= 19) && (count(" 10 E OK OWN 80F0") <= 22));
    CHECK(count(" 21 E OK BUS 6D") >= 19);
    CHECK(count(" 20 E OK BUS 7D") >= 19);
    clear();
    say("PUB 20 7D78");                                          /* also played by the PC now: no collision */
    say("PUB 12 A5");
    say("ONCE 12");
    run_ms(500u);
    CHECK(count(" 20 E OK OWN 7D78") >= 9);
    CHECK(count(" 12 E OK OWN A5") == 1);
    clear();
    say("SLEEP");
    run_ms(300u);
    CHECK(count("ASLEEP") == 1);
    CHECK(count("CMD") == 1);
    clear();
    say("WAKE");
    say("RUN 1");
    run_ms(400u);
    CHECK(count(" 21 E OK BUS") >= 4);
    bad();
    clear();
    say("RUN 0");
    run_ms(4300u);
    CHECK(count("IDLE") == 1);
    say("RUN 1");
    run_ms(16000u);
    CHECK(count(" 21 E OK BUS 6C") > 40);                        /* open for 3 s of 15 */
    CHECK(count(" 21 E OK BUS 6D") > 200);
    bad();
}

static void test_open_again(void)
{
    start("OPEN 19200 MASTER");
    run_ms(1000u);
    clear();
    say("OPEN 19200 MON");
    run_ms(1500u);
    CHECK(count(" 10 E OK BUS") > 10);
    say("CLOSE");
    clear();
    run_ms(500u);
    CHECK(N == 0u);
    say("OPEN 19200 SLAVE");
    run_ms(1500u);
    CHECK(count(" 10 E OK BUS") > 10);
    bad();
}

int main(void)
{
    test_monitor(19200u, 21);
    test_monitor(9600u, 11);
    test_slave();
    test_master();
    test_open_again();
    printf("%d checks, %d failures\n", Checks, Fails);
    return (Fails == 0) ? 0 : 1;
}
