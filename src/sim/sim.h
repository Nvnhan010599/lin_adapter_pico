/* sim.h - a LIN bus with the ECUs of the SafeCar network, inside the chip: to try the PC side before the transceiver is there
 *
 * The adapter works as always, only its port goes to this bus and not to the UART. The bus passes on whole bytes, with the
 * time they take; bytes that two nodes send at once are combined as on the wire.
 *
 * The other node fits what the PC has chosen:
 *   adapter is the master           -> it plays the seats
 *   adapter is a slave or monitor   -> it plays SRS, with the schedule table Normal
 * and it always sends every frame that the PC does not send itself, so no answer is missing and none comes twice.
 * SRS sets the belt lamps by what it hears from the seats: buckle open = on, latched = off, otherwise blinking. */
#ifndef SIM_H
#define SIM_H

#include "lin.h"

extern const lin_port_t Sim_Port;        /* for the adapter; its ctx is not used */

void sim_init(lin_t *adapter);           /* after lin_init(adapter, &Sim_Port, NULL) */

/* instead of lin_step(adapter): the bus and both nodes. Call it at least every 10 us or so, with the lock */
void sim_step(uint64_t now);

#endif
