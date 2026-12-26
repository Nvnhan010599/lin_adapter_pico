/* lin_sim.c - the adapter without hardware (Linux, macOS): the same code behind a pseudo terminal, in real time
 *
 *   lin_sim            alone on the bus
 *   lin_sim srs        with an ECU that is the master of examples' SafeCar network
 *   lin_sim seatpass   with a passenger seat, a slave
 *   lin_sim chip       as lin_adapter_sim.uf2: bus and ECUs of src/sim
 * The pins are wired in pairs, see pins.h.
 * Prints the name of the port to open. */
#define _GNU_SOURCE
#include "pins.h"
#include "proto.h"
#include "sim.h"
#include "wire.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
    proto_init(&AdapterProto, &Adapter, "SIM", "0.5", NULL, NULL);
    io_init(&Io, &Test_Pins);
    proto_use_io(&AdapterProto, &Io);
    bool chip = (argc > 1) && (strcmp(argv[1], "chip") == 0);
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
        if (argc > 1) {
            EcuProto.last_line = W.now;                      /* the ECU has no PC that could go away */
            proto_poll(&EcuProto, W.now);
            (void)proto_output(&EcuProto, &n);
            proto_sent(&EcuProto, n);
        }
        usleep(500);
    }
}
