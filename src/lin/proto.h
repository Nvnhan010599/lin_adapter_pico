/* proto.h - the line protocol between the PC and the adapter (docs/PROTOCOL.md). Knows no chip and no USB.
 * There may be several proto_t for one lin_t (USB and TCP): the channel belongs to the one that has opened it. */
#ifndef PROTO_H
#define PROTO_H

#include "io.h"
#include "lin.h"
#include <stddef.h>

#define PROTO_VERSION   "2"
#define PROTO_LINE      256u             /* longest line, without its end */
#define PROTO_OUT       65536u           /* 2 to 3 s of busy pins: a Wi-Fi may be silent for a moment */
#define PROTO_WATCHDOG  2000000u         /* us without a line from the PC: the channel is closed, the outputs take their safe value */

typedef struct proto {
    lin_t      *lin;
    io_t       *io;                      /* or NULL; belongs to the core of this protocol, needs no lock */
    const char *model;
    const char *firmware;
    void      (*lock)(void);             /* around every call of lin_...; may be NULL */
    void      (*unlock)(void);
    bool      (*more)(struct proto *p, char **w, size_t words);     /* further commands; answers them itself. NULL: none */
    void       *more_ctx;

    bool     hello;
    uint64_t last_line;
    char     line[PROTO_LINE + 1u];
    size_t   len;
    bool     too_long;

    char     out[PROTO_OUT];             /* ring: lines for the PC */
    size_t   head, count;
} proto_t;

void proto_init(proto_t *p, lin_t *lin, const char *model, const char *firmware, void (*lock)(void), void (*unlock)(void));

/* the pins, if there are any; after proto_init */
void proto_use_io(proto_t *p, io_t *io);

/* a line for the PC */
void proto_put(proto_t *p, const char *fmt, ...);

/* TRUE: another character may be fed. FALSE: the PC does not read, there is no room for an answer. */
bool proto_ready(const proto_t *p);
void proto_feed(proto_t *p, char c, uint64_t now);

/* timers and events; call it all the time */
void proto_poll(proto_t *p, uint64_t now);

/* the PC has gone: everything back to the start */
void proto_disconnect(proto_t *p);

/* next piece of output; *n bytes, take them off with proto_sent */
const char *proto_output(const proto_t *p, size_t *n);
void        proto_sent(proto_t *p, size_t n);

#endif
