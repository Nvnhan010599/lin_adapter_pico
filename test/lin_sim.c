/* lin_sim.c - the adapter without hardware (Linux, macOS): the same code behind a pseudo terminal, in real time
 *
 *   lin_sim            alone on the bus
 *   lin_sim srs        with an ECU that is the master of examples' SafeCar network
 *   lin_sim seatpass   with a passenger seat, a slave
 *   lin_sim chip       as lin_adapter_sim.uf2: bus and ECUs of src/sim
 *   lin_sim alone net  (or srs, seatpass, chip) and over TCP on this computer too, with the lock of src/net
 * The pins are wired in pairs, see pins.h.
 * Prints the name of the port to open; with "net" also the TCP port, which answers "LIN?" over UDP, too. */
#define _GNU_SOURCE
#include "net.h"
#include "pins.h"
#include "proto.h"
#include "sim.h"
#include "wire.h"
#include <arpa/inet.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static wire_t      W;
static wire_node_t AdapterNode, EcuNode;
static lin_t       Adapter, Ecu;
static io_t        Io;
static proto_t     AdapterProto, EcuProto;

static void tell_ecu(const char *const *lines)
{
    for (; *lines != NULL; lines++) {
        for (const char *c = *lines; *c != '\0'; c++) {
            proto_feed(&EcuProto, *c, W.now);
        }
        proto_feed(&EcuProto, '\n', W.now);
    }
}

static const char *const Frames[] = { "HELLO 2 ECU", NULL };
static const char *const Srs[] = {
    "OPEN 19200 MASTER", "FRAME 10 2 E", "FRAME 11 1 E", "FRAME 12 1 E", "FRAME 20 2 E", "FRAME 21 4 E", "FRAME 22 1 E", "PUB 10 80F0",
    "SLOT 1 10 10", "SLOT 1 20 10", "SLOT 1 21 10", "SLOT 1 - 10 11,12", "SLOT 1 22 10", "RUN 1", NULL };
static const char *const SeatPass[] = { "OPEN 19200 SLAVE", "FRAME 21 4 E", "PUB 21 6D5EFDFF", NULL };

static uint64_t real_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

/* ------------------------------ TCP ------------------------------ */
static net_t Net;
static int   Listen = -1, Udp = -1, Sock[NET_SESSIONS];

static void net_random(uint8_t *to, size_t n) { if (getrandom(to, n, 0) < 0) { abort(); } }
static bool net_save(const net_settings_t *s) { (void)s; return true; }
static void net_join(const net_settings_t *s) { (void)s; }
static net_state_t net_state(char ip[16], int *rssi)
{
    strcpy(ip, "127.0.0.1");
    *rssi = -50;
    return (Net.set.ssid[0] == '\0') ? NET_OFF : (strcmp(Net.set.pass, "wrong password") == 0) ? NET_BADPASS : NET_UP;
}
static const net_port_t NetPort = { net_random, net_save, net_join, net_state };

static void net_open(void)
{
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t          n = sizeof(a);
    Listen = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    Udp    = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0);
    if ((bind(Listen, (struct sockaddr *)&a, sizeof(a)) != 0) || (listen(Listen, 4) != 0)
        || (getsockname(Listen, (struct sockaddr *)&a, &n) != 0) || (bind(Udp, (struct sockaddr *)&a, sizeof(a)) != 0)) {
        perror("TCP");
        exit(1);
    }
    for (unsigned i = 0u; i < NET_SESSIONS; i++) {
        Sock[i] = -1;
    }
    net_init(&Net, &NetPort, "LIN-SIM", NULL, &Adapter, "SIM", "0.6.1", NULL, NULL);
    proto_use_io(&Net.proto, &Io);
    AdapterProto.more     = net_command;
    AdapterProto.more_ctx = &Net;
    printf("%d\n", ntohs(a.sin_port));
}

static void sock_close(int i)
{
    close(Sock[i]);
    Sock[i] = -1;
}

static void net_serve(void)
{
    char               buf[96], answer[96];
    struct sockaddr_in from;
    socklen_t          fl = sizeof(from);
    ssize_t            k  = recvfrom(Udp, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fl);
    if (k > 0) {
        net_found(&Net, buf, (size_t)k, answer);
        if (answer[0] != '\0') {
            (void)sendto(Udp, answer, strlen(answer), 0, (struct sockaddr *)&from, fl);
        }
    }
    int s = accept4(Listen, NULL, NULL, SOCK_NONBLOCK);
    if (s >= 0) {
        int replaced, i = net_accept(&Net, W.now, &replaced);
        if (i < 0) {
            close(s);
        } else {
            if (replaced >= 0) { close(Sock[replaced]); }
            Sock[i] = s;
        }
    }
    net_poll(&Net, W.now);
    for (int i = 0; i < (int)NET_SESSIONS; i++) {
        char   c;
        size_t n;
        k = -2;
        while ((Sock[i] >= 0) && net_ready(&Net, i) && ((k = read(Sock[i], &c, 1)) == 1)) {
            net_feed(&Net, i, c, W.now);
        }
        if (Sock[i] < 0) {
            continue;
        }
        const char *out = net_output(&Net, i, &n);
        ssize_t     m   = (n > 0u) ? send(Sock[i], out, n, MSG_NOSIGNAL) : 0;
        if (m > 0) {
            net_sent(&Net, i, (size_t)m);
        }
        if ((k == 0) || net_over(&Net, i)) {
            net_closed(&Net, i);
            sock_close(i);
        }
    }
}

int main(int argc, char **argv)
{
    int fd = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK);
    if ((fd < 0) || (grantpt(fd) != 0) || (unlockpt(fd) != 0)) {
        perror("pseudo terminal");
        return 1;
    }
    int hold = open(ptsname(fd), O_RDWR | O_NOCTTY);         /* keeps it alive while no program has it open */
    struct termios t;
    tcgetattr(hold, &t);
    cfmakeraw(&t);
    tcsetattr(hold, TCSANOW, &t);

    uint64_t start = real_us();
    W.now = 1000000u;
    wire_add(&W, &AdapterNode, &Adapter, 19200u);
    lin_init(&Adapter, &Wire_Port, &AdapterNode);
    proto_init(&AdapterProto, &Adapter, "SIM", "0.6.1", NULL, NULL);
    io_init(&Io, &Test_Pins);
    proto_use_io(&AdapterProto, &Io);
    bool chip = (argc > 1) && (strcmp(argv[1], "chip") == 0);
    bool net = (argc > 2) && (strcmp(argv[2], "net") == 0);
    if ((argc > 1) && (strcmp(argv[1], "alone") == 0)) {
        argc = 1;
    }
    if (chip) {
        lin_init(&Adapter, &Sim_Port, NULL);
        sim_init(&Adapter);
        argc = 1;
    }
    if (argc > 1) {
        wire_add(&W, &EcuNode, &Ecu, 19200u);
        lin_init(&Ecu, &Wire_Port, &EcuNode);
        proto_init(&EcuProto, &Ecu, "ECU", "0", NULL, NULL);
        tell_ecu(Frames);
        tell_ecu((strcmp(argv[1], "srs") == 0) ? Srs : SeatPass);
    }
    printf("%s\n", ptsname(fd));
    if (net) {
        net_open();
    }
    fflush(stdout);

    for (;;) {
        uint64_t now = real_us() - start + 1000000u;
        while (W.now < now) {
            if (chip) {
                W.now += WIRE_TICK;
                sim_step(W.now);
            } else {
                wire_tick(&W);
            }
        }
        char c;
        while (proto_ready(&AdapterProto) && (read(fd, &c, 1) == 1)) {
            proto_feed(&AdapterProto, c, W.now);
        }
        proto_poll(&AdapterProto, W.now);
        size_t      n;
        const char *s = proto_output(&AdapterProto, &n);
        if (n > 0u) {
            ssize_t k = write(fd, s, n);
            if (k > 0) {
                proto_sent(&AdapterProto, (size_t)k);
            }
        }
        if (net) {
            net_serve();
        }
        if (argc > 1) {
            EcuProto.last_line = W.now;                      /* the ECU has no PC that could go away */
            proto_poll(&EcuProto, W.now);
            (void)proto_output(&EcuProto, &n);
            proto_sent(&EcuProto, n);
        }
        usleep(500);
    }
}
