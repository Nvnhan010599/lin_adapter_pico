# Protocol between the PC and the LIN adapter, version 2

One ASCII line per command, answer or event. The adapter does everything that must be in time (break, sync, PID, checksum, schedule, responses); the PC only says *what* to send.

## Rules
- At most 128 characters, ended by `\n` (`\r\n` is accepted). Fields are separated by exactly one space. Keywords in capitals.
- `<id>`: LIN ID without parity, two hex digits, `00`..`3F`. `<cs>`: `E` enhanced, `C` classic. `<data>`: 1 to 8 bytes in hex without spaces. `-`: nothing.
- **Every command gets exactly one answer, in order**: `OK <command>` or `ERR <command> <code>`; `HELLO` gets `WELCOME`, `PING` gets `PONG`, `TIME` gets `TIME`. An unknown command gets `ERR ? SYNTAX`. An empty line is ignored: send one before `HELLO` to end the half line of a program that was here before.
- Events may come between two answers. Ignore events with a keyword you do not know.
- Serial port: 115200 8N1 (USB ignores it), DTR on. Opening the port with **1200 baud** starts the boot loader.

## Connection
| Command | Answer | |
|---|---|---|
| `HELLO 2 <name>` | `WELCOME 2 <model> <firmware>` | first. Closes a channel that is still open. Another version: `ERR HELLO VERSION` |
| `OPEN <baud> <MON\|SLAVE\|MASTER>` | `OK OPEN` | 1000 to 20000 baud. Forgets everything, listens, sets the clock to 0. A master sends nothing before `RUN` |
| `CLOSE` | `OK CLOSE` | silent; the transceiver sleeps |
| `PING` | `PONG <ts>`, `PONG -` if the channel is closed | every 500 ms. After 2 s without any line the adapter closes the channel; `OPEN` again is enough |

## Frames and data
| Command | |
|---|---|
| `FRAME <id> <len> <cs>` | declares a frame. Do this for every frame of the LDF, also for those of others. 3C and 3D are declared already |
| `PUB <id> <data>` | from the next header on, answer this ID with this data. The length must be that of `FRAME`; another `FRAME` with another length takes it back |
| `UNPUB <id>` | stop answering |

Frames that are not declared are reported too: they end after 40 bits of silence, and the adapter finds out the checksum model.

## Master
| Command | |
|---|---|
| `SLOT <table> <id> <ms>` | adds a slot to a table (1..8, up to 32 slots). `<ms>`: up to 60000, one decimal allowed (`7.5`). `RANGE` if the frame could need longer: 1.4 × (34 + 10 × (len + 1)) bits |
| `SLOT <table> - <ms> <id>[,<id>...]` | a sporadic slot: sends the first ID of the list that waits (`ONCE`), stays empty if none does; up to 16 IDs, all declared. Without a list: always empty |
| `CLEAR <table>` | empties it; `STATE` while it runs |
| `RUN <table>` | repeats this table; a change comes at the border of a slot. `RUN 0`: no more headers |
| `ONCE <id>` | this frame waits for a sporadic slot that lists it. `PUB` first. Asked twice before it was sent counts once; after an error it goes on waiting. `UNKNOWN` if no table lists it |
| `SLEEP` | go-to-sleep command in the next slot, then table 0. Forgets what waits from `ONCE`. On a sleeping bus nothing is sent |

After `OPEN` a master listens for 500 ms: a `RUN` in that time is answered at once and starts afterwards. If another master is heard meanwhile: `CONFLICT`, and nothing starts. A header of another master in the 500 ms before `RUN`: `ERR RUN BUSY`.

`RUN` on a sleeping bus, or as the first thing after `OPEN` when nobody was heard, sends a wake-up pulse and waits 100 ms before the first header.

`WAKE` (master and slave): wake-up pulse of 1 ms. Sends nothing, but answers `OK`, if the bus is awake. A `SLEEP` that has not gone out yet is taken back; if it is going out, the bus sleeps and is woken up again. A master needs `RUN` again.

A master answers only its own headers, never those of another master.

## Pins (since firmware 0.5)
Digital, PWM and analog pins, for the PC to play switches and sensors and to watch outputs of an ECU. They need `HELLO`, but no `OPEN`: they work with and without LIN. An older firmware answers `ERR ? SYNTAX`.

| Command | |
|---|---|
| `PIN <gp> DI <UP\|NONE>` | digital input, with pull-up or without. Reports its level at once and every change |
| `PIN <gp> DO <safe>` | digital output, `0` or `1` |
| `PIN <gp> PWM <safe> <hz>` | PWM output. Duty 0 to 10000 (0.01 %), 10 to 100000 Hz |
| `PIN <gp> AI <ms>` | analog input, GP26 to GP28 or 30; one value every 1 to 60000 ms |
| `PIN <gp> OFF` | open input |
| `SET <gp> <value>` | level or duty of an output. `UNKNOWN`: not an output. `STATE`: no `PIN` since the outputs went to their safe value |
| `TIME` | `TIME <now>`, or `TIME -` when no pin is in use or the outputs went to their safe value |

Event: `IN <now> <gp> <value>`; the value is the level, or millivolts (average of 16 samples).

- `<gp>` is decimal: 0 to 3, 7 to 22, 26 to 28, and 30 for the temperature sensor of the chip. LIN has 4 to 6. Everything else: `RANGE`.
- `<now>`: microseconds since the adapter was switched on. It is not the `<ts>` of the LIN events; `OPEN` does not change it.
- **Safe value:** an output takes it with `PIN`, and again after `HELLO`, when the port is closed, and after 2 s without any line from the PC. Inputs are switched off then. After a reset, every pin is an open input until `PIN`.
- `BUSY`: two pins with the same (`gp` / 2) modulo 8 have the same PWM frequency; GP(n) and GP(n+16) cannot both be PWM.
- An input reports at most once per millisecond, and always the level it has in the end. Shorter pulses can be missed.

## Events
| Event | |
|---|---|
| `RX <ts> <id> <cs> <result> <OWN\|BUS> <data>` | a frame is over. `OWN`: the response was sent by the adapter |
| `WAKEUP <ts>` | something moved on a sleeping bus. If it was the first header of a master, its frame follows |
| `ASLEEP <ts> <CMD\|IDLE>` | go-to-sleep command, or 4 s of silence |
| `CONFLICT <ts>` | another master has sent a header while ours was running or about to: the adapter has gone to table 0 |
| `NOBUS <ts>` | the adapter does not hear what it sends: no 12 V, SLP_N low, wrong wiring, LIN shorted. Told once until it hears something |
| `LOST <n>` | the PC did not read fast enough: n events are missing |

`<ts>`: microseconds since `OPEN`, a 64-bit number that never wraps; of a frame, the start of its break.

| Result | | `<data>` |
|---|---|---|
| `OK` | | the data |
| `NORESP` | nobody answered | `-` |
| `SHORT` | bytes missing | what came |
| `CHK` | wrong checksum or a damaged byte | the data; of a frame that is not declared, also the checksum |
| `BIT` | the adapter read back something else than it sent: two nodes answer the same ID | what came |
| `PARITY` | wrong parity bits; `<id>` are the 6 bits received | `-` |
| `SYNC` | no 0x55 after the break; `<id>` is `-` | `-` |

`<cs>` is `-` where it is not known: a frame that is not declared with `NORESP`, `SHORT` or `CHK`, and every damaged header.

## Bits without a signal
They are 1 (recessive), in the frames of the PC as in those of an ECU (LIN; AUTOSAR `ComTxIPduUnusedAreasDefault` = 0xFF). The adapter sends the bytes as they are. A receiver does not check them.

## Codes
`VERSION` · `SYNTAX` · `RANGE` · `STATE` (no `HELLO`, no `OPEN`, or the table runs) · `ROLE` (not for this role) · `UNKNOWN` (no `FRAME`, no `PUB`, empty table) · `FULL` · `BUSY`

## Example: two seats for an ECU that is the master
```
> HELLO 2 CANStudio
< WELCOME 2 PICO2W 0.5
> OPEN 19200 SLAVE
< OK OPEN
> FRAME 10 2 E
< OK FRAME
> FRAME 21 4 E
< OK FRAME
> PUB 21 7FFFFFFF
< OK PUB
< RX 152300 10 E OK BUS 80F0
< RX 172300 21 E OK OWN 7FFFFFFF
```

## Later
`FAULT <id> <NONE|SILENT|BADCS|SHORT|DELAY> <ms>`: errors on purpose.
