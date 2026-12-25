# Protocol between the PC and the LIN adapter, version 1

One ASCII line per command, answer or event. The adapter does everything that must be in time (break, sync, PID, checksum, schedule, responses); the PC only says *what* to send.

## Rules
- At most 128 characters, ended by `\n` (`\r\n` is accepted). Fields are separated by exactly one space. Keywords in capitals.
- `<id>`: LIN ID without parity, two hex digits, `00`..`3F`. `<cs>`: `E` enhanced, `C` classic. `<data>`: 1 to 8 bytes in hex without spaces. `-`: nothing.
- **Every command gets exactly one answer, in order**: `OK <command>` or `ERR <command> <code>`; `HELLO` gets `WELCOME`, `PING` gets `PONG`. An unknown command gets `ERR ? SYNTAX`.
- Events may come between two answers. Ignore events with a keyword you do not know.
- Serial port: 115200 8N1 (USB ignores it), DTR on. Opening the port with **1200 baud** starts the boot loader.

## Connection
| Command | Answer | |
|---|---|---|
| `HELLO 1 <name>` | `WELCOME 1 <model> <firmware>` | first. Closes a channel that is still open. Another version: `ERR HELLO VERSION` |
| `OPEN <baud> <MON\|SLAVE\|MASTER>` | `OK OPEN` | 1000 to 20000 baud. Forgets everything, listens, sets the clock to 0. A master sends nothing before `RUN` |
| `CLOSE` | `OK CLOSE` | silent; the transceiver sleeps |
| `PING` | `PONG <ts>` | every 500 ms. After 2 s without any line the adapter closes the channel; `OPEN` again is enough |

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
| `SLOT <table> <id> <ms>` | adds a slot to a table (1..8, up to 32 slots). `RANGE` if the frame could need longer: 1.4 × (34 + 10 × (len + 1)) bits |
| `SLOT <table> - <ms>` | a sporadic slot: empty unless something waits from `ONCE` |
| `CLEAR <table>` | empties it; `STATE` while it runs |
| `RUN <table>` | repeats this table; a change comes at the border of a slot. `RUN 0`: no more headers |
| `ONCE <id>` | this frame in the next free sporadic slot, once. `PUB` first. Twice before it was sent counts once |
| `SLEEP` | go-to-sleep command in the next slot, then table 0 |

The adapter listens for 500 ms after `OPEN` before it lets a table run: until then the answer to `RUN` waits (and so do the commands after it). A header of another master in the last 500 ms: `BUSY`.

`WAKE` (master and slave): wake-up pulse of 1 ms. Sends nothing, but answers `OK`, if the bus is awake. A master then waits 100 ms before its first header; it needs `RUN` again after `SLEEP`.

A master answers only its own headers, never those of another master.

## Events
| Event | |
|---|---|
| `RX <ts> <id> <cs> <result> <OWN\|BUS> <data>` | a frame is over. `OWN`: the response was sent by the adapter |
| `WAKEUP <ts>` | something moved on a sleeping bus. If it was the first header of a master, its frame follows |
| `ASLEEP <ts> <CMD\|IDLE>` | go-to-sleep command, or 4 s of silence |
| `CONFLICT <ts>` | another master has sent a header while ours was running: the adapter has gone to table 0 |
| `NOBUS <ts>` | the adapter does not hear what it sends: no 12 V, SLP_N low, wrong wiring, LIN shorted. Told once until it hears something |
| `LOST <n>` | the PC did not read fast enough: n events are missing |

`<ts>`: microseconds since `OPEN`; of a frame, the start of its break.

| Result | | `<data>` |
|---|---|---|
| `OK` | | the data |
| `NORESP` | nobody answered | `-` |
| `SHORT` | bytes missing | what came |
| `CHK` | wrong checksum or a damaged byte | the data; of a frame that is not declared, also the checksum |
| `BIT` | the adapter read back something else than it sent: two nodes answer the same ID | what came |
| `PARITY` | wrong parity bits; `<id>` are the 6 bits received | `-` |
| `SYNC` | no 0x55 after the break; `<id>` is `-` | `-` |

`<cs>` is `-` where it is not known.

## Codes
`VERSION` · `SYNTAX` · `RANGE` · `STATE` (no `HELLO`, no `OPEN`, or the table runs) · `ROLE` (not for this role) · `UNKNOWN` (no `FRAME`, no `PUB`, empty table) · `FULL` · `BUSY`

## Example: two seats for an ECU that is the master
```
> HELLO 1 CANStudio
< WELCOME 1 PICO2W 0.1
> OPEN 19200 SLAVE
< OK OPEN
> FRAME 10 2 E
< OK FRAME
> FRAME 21 4 E
< OK FRAME
> PUB 21 1FFF0300
< OK PUB
< RX 152300 10 E OK BUS 8000
< RX 172300 21 E OK OWN 1FFF0300
```

## Later
`FAULT <id> <NONE|SILENT|BADCS|SHORT|DELAY> <ms>`: errors on purpose.
