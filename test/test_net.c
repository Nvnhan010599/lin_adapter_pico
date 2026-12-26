/* test_net.c - the lock of the TCP connection and the setup over USB */
#include "net.h"
#include "sha256.h"
#include <stdio.h>
#include <string.h>

static unsigned Checks, Failures;
#define CHECK(c) do { Checks++; if (!(c)) { Failures++; printf("line %d: %s\n", __LINE__, #c); } } while (0)

static void set_baud(void *c, uint32_t b) { (void)c; (void)b; }
static void tx(void *c, uint8_t b)        { (void)c; (void)b; }
static void low(void *c, bool on)         { (void)c; (void)on; }
static const lin_port_t Wire = { set_baud, tx, low, low };

static uint8_t        Next;
static bool           FlashOk = true;
static unsigned       Saves, Joins;
static net_settings_t Saved;
static void random_bytes(uint8_t *to, size_t n) { while (n-- > 0u) { *to++ = Next++; } }
static bool save(const net_settings_t *s)       { Saves++; Saved = *s; return FlashOk; }
static void join(const net_settings_t *s)       { (void)s; Joins++; }
static net_state_t state(char ip[16], int *rssi) { strcpy(ip, "192.168.1.50"); *rssi = -51; return NET_UP; }
static const net_port_t Port = { random_bytes, save, join, state };

static lin_t    Lin;
static net_t    N;
static proto_t  Usb;
static uint64_t Now = 1000000u;
static char     Out[4096];

static const char *usb(const char *line)
{
    size_t n, at = 0u;
    for (const char *c = line; *c != '\0'; c++) { proto_feed(&Usb, *c, Now); }
    proto_feed(&Usb, '\n', Now);
    for (const char *s = proto_output(&Usb, &n); n > 0u; s = proto_output(&Usb, &n)) {
        memcpy(&Out[at], s, n);
        at += n;
        proto_sent(&Usb, n);
    }
    Out[at] = '\0';
    return Out;
}

static const char *tcp(int i, const char *line)
{
    size_t n, at = 0u;
    if (line != NULL) {
        for (const char *c = line; *c != '\0'; c++) { net_feed(&N, i, *c, Now); }
        net_feed(&N, i, '\n', Now);
    }
    for (const char *s = net_output(&N, i, &n); n > 0u; s = net_output(&N, i, &n)) {
        memcpy(&Out[at], s, n);
        at += n;
        net_sent(&N, i, n);
    }
    Out[at] = '\0';
    return Out;
}

static void hex(char *to, const uint8_t *b, size_t n)
{
    for (size_t i = 0u; i < n; i++) { sprintf(&to[2u * i], "%02x", b[i]); }
}

static void hash_vectors(void)
{
    uint8_t  d[32];
    char     h[65] = "";
    sha256_t s;
    sha256_start(&s);
    sha256_add(&s, "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56u);
    sha256_end(&s, d);
    hex(h, d, 32u);
    CHECK(strcmp(h, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1") == 0);
    hmac_sha256((const uint8_t *)"Jefe", 4u, "what do ya want for nothing?", 28u, d);        /* RFC 4231, case 2 */
    hex(h, d, 32u);
    CHECK(strcmp(h, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843") == 0);
}

#define THEIRS "00112233445566778899aabbccddeeff"
/* the first answer of a connection -> what a PC with the key says */
static void unlock_text(const char *hello, const char *who, char line[120])
{
    char    nonce[33], text[128], mac[65];
    uint8_t d[32];
    CHECK(sscanf(hello, "LOCKED 1 LIN-TEST %32s", nonce) == 1);
    int n = sprintf(text, "%s LIN-TEST %s " THEIRS, who, nonce);
    hmac_sha256(N.set.key, NET_KEY, text, (size_t)n, d);
    hex(mac, d, 32u);
    sprintf(line, "UNLOCK " THEIRS " %s", mac);
}

static int connect_pc(void)
{
    int  replaced, i = net_accept(&N, Now, &replaced);
    char line[120];
    unlock_text(tcp(i, NULL), "PC", line);
    tcp(i, line);
    return i;
}

static void setup(const net_settings_t *set)
{
    lin_init(&Lin, &Wire, NULL);
    proto_init(&Usb, &Lin, "T", "0", NULL, NULL);
    net_init(&N, &Port, "LIN-TEST", set, &Lin, "T", "0", NULL, NULL);
    Usb.more = net_command;
    Usb.more_ctx = &N;
}

static void over_usb(void)
{
    char line[300];
    int  replaced;
    setup(NULL);
    CHECK(net_accept(&N, Now, &replaced) == -1);                     /* no key yet: no door */
    CHECK(strcmp(usb("NET"), "OK NET UP 192.168.1.50 -51 - LIN-TEST\n") == 0);
    CHECK(strcmp(usb("WIFI 4e68c3a0 6d61742d6b686175"), "OK WIFI\n") == 0);
    CHECK((Joins == 1u) && (strcmp(Saved.ssid, "Nh\xc3\xa0") == 0) && (strcmp(Saved.pass, "mat-khau") == 0));
    CHECK(strstr(usb("NET"), " 4e68c3a0 ") != NULL);
    CHECK(strstr(Out, "6d61742d") == NULL);                          /* never tells the password */
    CHECK(strcmp(usb("WIFI 41 -"), "OK WIFI\n") == 0 && N.set.pass[0] == '\0');
    CHECK(strcmp(usb("WIFI 41 41"), "ERR WIFI RANGE\n") == 0);
    CHECK(strcmp(usb("WIFI 41"), "ERR WIFI SYNTAX\n") == 0);
    CHECK(strcmp(usb("WIFI 4 -"), "ERR WIFI SYNTAX\n") == 0);
    CHECK(strcmp(usb("WIFI 4100 -"), "ERR WIFI SYNTAX\n") == 0);
    strcpy(line, "WIFI ");                                           /* the longest: 32 and 63 */
    for (int i = 0; i < 32; i++) { strcat(line, "41"); }
    strcat(line, " ");
    for (int i = 0; i < 63; i++) { strcat(line, "42"); }
    CHECK(strcmp(usb(line), "OK WIFI\n") == 0 && strlen(N.set.ssid) == 32u && strlen(N.set.pass) == 63u);
    CHECK(strncmp(usb("NET"), "OK NET UP", 9u) == 0 && strstr(Out, "LIN-TEST\n") != NULL);
    strcat(line, "42");
    CHECK(strcmp(usb(line), "ERR WIFI SYNTAX\n") == 0);
    CHECK(strncmp(usb("KEY"), "OK KEY LIN-TEST ", 16u) == 0);
    strcpy(line, Out);
    CHECK(strcmp(usb("KEY"), line) == 0);                            /* a second PC gets the same */
    CHECK(strncmp(usb("KEY NEW"), "OK KEY", 6u) == 0 && strcmp(Out, line) != 0);
    CHECK(strcmp(usb("KEY OLD"), "ERR KEY SYNTAX\n") == 0);
    CHECK(strcmp(usb("WIFI -"), "OK WIFI\n") == 0 && N.set.ssid[0] == '\0' && N.set.has_key);
    usb("HELLO 2 X");
    CHECK(strcmp(usb("OPEN 19200 MON"), "OK OPEN\n") == 0);
    unsigned saves = Saves;
    CHECK(strcmp(usb("WIFI 41 -"), "ERR WIFI STATE\n") == 0 && strcmp(usb("KEY NEW"), "ERR KEY STATE\n") == 0);
    CHECK(Saves == saves);
    usb("CLOSE");
    FlashOk = false;
    CHECK(strcmp(usb("WIFI 41 -"), "ERR WIFI FLASH\n") == 0 && N.set.ssid[0] == '\0');
    FlashOk = true;
}

static void the_lock(void)
{
    net_settings_t set = { .ssid = "a", .has_key = true, .key = { 1, 2, 3 } };
    char line[120], first[120], found[96];
    int  replaced;
    setup(&set);
    int i = net_accept(&N, Now, &replaced);
    CHECK((i >= 0) && (replaced == -1));
    strcpy(first, tcp(i, NULL));
    CHECK(strcmp(tcp(i, "HELLO 2 X"), "ERR UNLOCK SYNTAX\n") == 0 && net_over(&N, i) && !Usb.lin->open);
    CHECK(strcmp(tcp(i, "HELLO 2 X"), "") == 0);
    net_closed(&N, i);

    i = net_accept(&N, Now, &replaced);
    char second[120];
    strcpy(second, tcp(i, NULL));
    CHECK(strcmp(first, second) != 0);
    unlock_text(first, "PC", line);                                  /* heard earlier, said again */
    CHECK(strcmp(tcp(i, line), "ERR UNLOCK KEY\n") == 0 && net_over(&N, i));
    net_closed(&N, i);

    i = net_accept(&N, Now, &replaced);
    unlock_text(tcp(i, NULL), "LIN", line);                          /* our own kind of proof */
    CHECK(strcmp(tcp(i, line), "ERR UNLOCK KEY\n") == 0);
    net_closed(&N, i);

    i = net_accept(&N, Now, &replaced);
    unlock_text(tcp(i, NULL), "PC", line);
    CHECK(strncmp(tcp(i, line), "OK UNLOCK ", 10u) == 0 && strlen(Out) == 75u);
    CHECK(strcmp(tcp(i, "\nHELLO 2 PC"), "WELCOME 2 T 0\n") == 0);
    CHECK(strcmp(tcp(i, "KEY"), "ERR ? SYNTAX\n") == 0);             /* only over USB */
    CHECK(strcmp(tcp(i, "WIFI -"), "ERR ? SYNTAX\n") == 0);
    CHECK(strcmp(tcp(i, "OPEN 19200 MASTER"), "OK OPEN\n") == 0);

    /* USB at the same time: the channel belongs to the one that has opened it */
    CHECK(strcmp(usb("HELLO 2 Y"), "WELCOME 2 T 0\n") == 0 && Lin.open);
    CHECK(strcmp(usb("OPEN 19200 MON"), "ERR OPEN BUSY\n") == 0);
    CHECK(strcmp(usb("RUN 0"), "ERR RUN STATE\n") == 0 && strcmp(usb("CLOSE"), "ERR CLOSE STATE\n") == 0 && Lin.open);
    CHECK(strcmp(usb("PING"), "PONG -\n") == 0 && strcmp(tcp(i, "PING"), "PONG 0\n") == 0);
    CHECK(strcmp(usb("KEY NEW"), "ERR KEY STATE\n") == 0);
    proto_disconnect(&Usb);
    CHECK(Lin.open);

    /* a second PC: not while the first one is there */
    Now += 1000000u;
    int k = net_accept(&N, Now, &replaced);
    CHECK((k >= 0) && (k != i) && (replaced == -1));
    unlock_text(tcp(k, NULL), "PC", line);
    CHECK(strcmp(tcp(k, line), "ERR UNLOCK BUSY\n") == 0 && Lin.open);
    net_closed(&N, k);
    /* strangers at the door push out only each other */
    k = net_accept(&N, Now, &replaced);
    CHECK((net_accept(&N, Now + 1u, &replaced) == k) && (replaced == k));
    net_poll(&N, Now);
    CHECK(Lin.open && !net_over(&N, i));
    net_closed(&N, k);

    /* its Wi-Fi is gone: after 2 s the channel closes, and the next one gets in */
    Now += 2000000u;
    net_poll(&N, Now);
    CHECK(!Lin.open);
    k = connect_pc();
    CHECK(strncmp(Out, "OK UNLOCK", 9u) == 0 && net_over(&N, i) && !net_over(&N, k));
    CHECK(strcmp(tcp(k, "HELLO 2 Z"), "WELCOME 2 T 0\n") == 0);
    net_closed(&N, i);
    CHECK(strcmp(tcp(k, "OPEN 19200 SLAVE"), "OK OPEN\n") == 0);     /* closing the old one changes nothing */
    net_closed(&N, k);
    CHECK(!Lin.open);
    CHECK(strcmp(usb("HELLO 2 Y"), "WELCOME 2 T 0\n") == 0 && strcmp(usb("OPEN 19200 MON"), "OK OPEN\n") == 0);
    usb("CLOSE");

    /* nobody may stand at the door for ever, or be silent for ever */
    i = net_accept(&N, Now, &replaced);
    tcp(i, NULL);
    net_poll(&N, Now + NET_UNLOCK_US - 1u);
    CHECK(!net_over(&N, i));
    net_poll(&N, Now + NET_UNLOCK_US);
    CHECK(net_over(&N, i));
    net_closed(&N, i);
    i = connect_pc();
    net_poll(&N, Now + NET_SILENCE_US);
    CHECK(net_over(&N, i));
    net_closed(&N, i);

    /* a new key throws everybody out */
    i = connect_pc();
    usb("KEY NEW");
    CHECK(net_over(&N, i));
    net_closed(&N, i);

    /* rubbish */
    i = net_accept(&N, Now, &replaced);
    tcp(i, NULL);
    for (int c = 0; c < 1000; c++) { net_feed(&N, i, (char)(c | 0x80), Now); }
    CHECK(strcmp(tcp(i, NULL), "ERR UNLOCK SYNTAX\n") == 0 && net_over(&N, i));

    net_found(&N, "LIN?", 4u, found);
    CHECK(strcmp(found, "LIN! LIN-TEST T 0 47902") == 0);
    net_found(&N, "LIN", 3u, found);
    CHECK(found[0] == '\0');
}

int main(void)
{
    hash_vectors();
    over_usb();
    the_lock();
    printf("%u checks, %u failures\n", Checks, Failures);
    return (Failures == 0u) ? 0 : 1;
}
