/* proto.h - the line protocol between the PC and the adapter (docs/PROTOCOL.md). Knows no chip and no USB. */
#ifndef PROTO_H
#define PROTO_H

#include "lin.h"
#include <stddef.h>

#define PROTO_VERSION   "1"
#define PROTO_LINE      128u             /* longest line, without its end */
#define PROTO_OUT       8192u
#define PROTO_WATCHDOG  2000000u         /* us without a line from the PC: the channel is closed */

typedef struct {
    lin_t      *lin;
    const char *model;
    const char *firmware;
    void      (*lock)(void);             /* around every call of lin_...; may be NULL */
    void      (*unlock)(void);

    bool     hello;
    uint64_t last_line;
    char     line[PROTO_LINE + 1u];
    size_t   len;
    bool     too_long;
    uint8_t  pending_run;                /* RUN waits for the end of the listening time, 0 = no */

    char     out[PROTO_OUT];             /* ring: lines for the PC */
    size_t   head, count;
} proto_t;

void proto_init(proto_t *p, lin_t *lin, const char *model, const char *firmware, void (*lock)(void), void (*unlock)(void));

/* TRUE: another character may be fed. FALSE: the answer to the last line is still to come, or the PC does not read. */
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
