/* board.h - the pins (GP numbers; the pin of the board in brackets) */
#ifndef BOARD_H
#define BOARD_H

#define LIN_UART        uart1
#define LIN_PIN_TX      4u               /* [6] -> TXD of the transceiver */
#define LIN_PIN_RX      5u               /* [7] <- RXD, 3.3 V! */
#define LIN_PIN_SLP_N   6u               /* [9] -> SLP_N: high = awake */

#define FIRMWARE        "0.6.1"
#ifdef SIMULATED_BUS
#define MODEL           "PICO2W-SIM"     /* so that nobody takes its data for real */
#else
#define MODEL           "PICO2W"
#endif

#endif
