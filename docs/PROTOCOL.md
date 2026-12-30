# Protocol between the PC and the LIN adapter, version 2

One ASCII line per command, answer or event. The adapter does everything that must be in time (break, sync, PID, checksum, schedule, responses); the PC only says *what* to send.

## Rules
- At most 256 characters (128 before firmware 0.5), ended by `\n` (`\r\n` is accepted). Fields are separated by exactly one space. Keywords in capitals.
- `<id>`: LIN ID without parity, two hex digits, `00`..`3F`. `<cs>`: `E` enhanced, `C` classic. `<data>`: 1 to 8 bytes in hex without spaces. `-`: nothing.
- **Every command gets exactly one answer, in order**: `OK <command>` or `ERR <command> <code>`; `SET` adds the time, `HELLO` gets `WELCOME`, `PING` gets `PONG`, `TIME` gets `TIME`. An unknown command gets `ERR ? SYNTAX`. An empty line is ignored: send one before `HELLO` to end the half line of a program that was here before.
- Events may come between two answers. Ignore events with a keyword you do not know.
- Serial port: 115200 8N1 (USB ignores it), DTR on. Opening the port with **1200 baud** starts the boot loader.

## Connection
| Command | Answer | |
|---|---|---|
| `HELLO 2 <name>` | `WELCOME 2 <model> <firmware>` | first. Closes a channel that is still open. Another version: `ERR HELLO VERSION` |
| `OPEN <baud> <MON\|SLAVE\|MASTER>` | `OK OPEN` | 1000 to 20000 baud. Forgets everything, listens, sets the clock to 0. A master sends nothing before `RUN` |
| `CLOSE` | `OK CLOSE` | silent; the transceiver sleeps |
| `PING` | `PONG <ts>`, `PONG -` if the channel is closed | every 500 ms. After 2 s without any line the adapter closes the channel; `OPEN` again is enough |

USB and Wi-Fi may be connected at the same time. The channel belongs to the one that has opened it; the other one gets `ERR OPEN BUSY`, `PONG -`, `STATE` for the rest, and no events.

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

## Pins (since firmware 0.6)
Digital, PWM and analog pins, for the PC to play switches and sensors and to watch outputs of an ECU. They need `HELLO`, but no `OPEN`: they work with and without LIN. An older firmware answers `ERR ? SYNTAX`.

USB and Wi-Fi may be connected at the same time. The pins belong to the one that has sent `PIN` first, until its `HELLO`, its end or 2 s of silence; the other one gets `ERR PIN BUSY`, `ERR SET STATE` and `TIME -`. The pins and the LIN channel may belong to different ones.

| Command | |
|---|---|
| `PIN <gp> DI <UP\|NONE>` | digital input, with pull-up or without. Reports its level at once and every change |
| `PIN <gp> DO <safe>` | digital output, `0` or `1` |
| `PIN <gp> PWM <safe> <hz>` | PWM output. Duty 0 to 10000 (0.01 %), 10 to 100000 Hz |
| `PIN <gp> AI <ms>` | analog input, GP26 to GP28 or 30; one value every 1 to 60000 ms |
| `PIN <gp> OFF` | open input |
| `SET <gp> <value>` | level or duty of an output. Answer `OK SET <now>`: when the pin was set (since firmware 0.6.2; only `OK SET` before). `UNKNOWN`: not an output. `STATE`: no `PIN` since the outputs went to their safe value |
| `TIME` | `TIME <now>`, or `TIME -` when no pin is in use or the outputs went to their safe value |

Event: `OUT <now> <gp> <value>` (since 0.8): a job, see below, has set an output.

Event: `IN <now> <gp> <value>`; the value is the level, or millivolts. Since firmware 0.7 they are the mean of all the time since the last value (200 000 samples per second for all analog inputs together), so a PWM signal gives its mean without a filter; `<now>` is the end of that time. Before: 16 samples.

- `<gp>` is decimal: 0 to 3, 7 to 22, 26 to 28, and 30 for the temperature sensor of the chip. LIN has 4 to 6. Everything else: `RANGE`.
- `<now>`: microseconds since the adapter was switched on. Compare the `<now>` of `SET` and `IN` to measure how fast an ECU answers: USB and Wi-Fi have no part in it. It is not the `<ts>` of the LIN events; `OPEN` does not change it.
- **Safe value:** an output takes it with `PIN`, and again after `HELLO`, when the port is closed, and after 2 s without any line from the PC. Inputs are switched off then. After a reset, every pin is an open input until `PIN`.
- `BUSY` also: two pins with the same (`gp` / 2) modulo 8 have the same PWM frequency; GP(n) and GP(n+16) cannot both be PWM.
- An input reports every change with its own time, to a few microseconds (since firmware 0.7). A burst of 200 changes gets through, in the long run 2000 per second and pin; what is more is left out, but the level it has in the end always arrives. Before 0.7: one report per millisecond, shorter pulses could be missed.

## Jobs: what the Pico does by itself (since firmware 0.8)
A rule ("when GP16 goes up, set GP9 500 us later") or a sequence with exact times. The PC loads it before; then neither USB nor Wi-Fi nor the PC has a part in it. 16 jobs with 64 steps each.

| Command | |
|---|---|
| `JOB <n> START <times> <period>` | job 1 to 16 begins with `GO`. `<times>`: how often, 0 = until it is switched off; then every `<period>` us, 100 at least (0 if it runs once) |
| `JOB <n> RISE\|FALL <gp> <times>` | begins when this input changes; `<times>` 0 = every time. While it runs, another change does not start it again |
| `STEP <n> <us> <gp> <value>` | `<us>` after the trigger set this output (as `SET`). In the order of time; within the period |
| `GO <n>` | the job is complete: begin, or wait for the input |
| `JOB <n> OFF` | forget it. The outputs stay as they are |

Events: `OUT <now> <gp> <value>` for each step, `DONE <now> <n> <times>` when a job has run as often as it should. More than 2000 `OUT` per second and pin are left out, but the last value always arrives.

- Times count from the moment of the trigger as the clock of the Pico has it, not from the end of the step before: nothing adds up. A step comes a few microseconds after its time.
- `STATE`: no pins set up, `STEP` or `GO` without `JOB`, `GO` without steps. `UNKNOWN`: not an input, not an output. `RANGE`: number, time or value.
- `HELLO`, 2 s of silence and another `PIN` for a pin that it uses end a job; so an ECU is never left with a sequence that nobody watches.

### Handlers of scripts (firmware 0.9)

CANStudio compiles the handlers of a script (its `scripting/picocode.py`) for the stack machine in `src/io/vm.h`. All numbers are doubles, on the line as
the 16 hex digits of their bytes, low byte first; NaN is `None`. There is one program at a time.

| Command | Meaning |
|---|---|
| `PROG OFF` | stop and forget it. The outputs stay as they are. Without any pin set up it asks for the pins, as `PIN` does: handlers of LIN need none (0.10) |
| `PROG CODE <offset> <hex>` | bytes of the program, 16384 at most |
| `PROG VAR <n> <double>` | start value of global 1 to 127. Global 0: seconds that the clock of the Pico is ahead of the time that `now()` shall give; it can be set again while the program runs |
| `PROG HOOK <gp> <entry>` | call this address when the input changes, 64 at most. The argument is the level, or mV. 64 + ID (0.10): when this LIN frame has come without error from another node |
| `PROG SEEN <id> <hex>` | last data of a LIN frame, ID in decimal, for handlers that look at it (0.10) |
| `PROG GO <length> <globals>` | run |

Events: `VAR <now> <n> <double>` a global has another value, once per ms at most, the last value always arrives. `SAY <now> <n> <double>...` message `n` of the program.
`PUB <now> <n> <hex>` a handler has changed the data of a LIN frame that this connection publishes: `n` modulo 256 is the ID, the rest a number of the program; 8 bytes, those after the frame are FF (0.10).
`FAIL <now> <n> <double>` a handler has been stopped at mark `n`, the number says why (`vm_error_t`). Changes of outputs come as `OUT`.
A handler has 20000 instructions. Setting up a pin, `HELLO`, 2 s of silence and the end of the connection stop the program. `STATE`: no pins set up, or a program is running.

## Over Wi-Fi (firmware 0.5)
### Setting it up: only over USB
| Command | Answer | |
|---|---|---|
| `NET` | `OK NET <state> <ip> <dBm> <ssid> <name>` | `OFF`, `JOINING`, `UP`, `BADPASS`, `NOTFOUND`, `FAILED`; the last three are tried again. `<ip>` and `<ssid>` may be `-`. `<name>`: `LIN-` and the end of the serial number |
| `WIFI <ssid> <password>` | `OK WIFI` | both in hex (UTF-8); `-` = no password. Saved, then the adapter connects; watch it with `NET` |
| `WIFI -` | `OK WIFI` | forgets the Wi-Fi |
| `KEY` | `OK KEY <name> <key>` | the key, 32 hex digits; the first time it is made. Without a key nobody gets in over Wi-Fi |
| `KEY NEW` | `OK KEY <name> <key>` | another key: every PC has to fetch it again |

`WIFI` and a new key need a closed channel (`STATE`), because writing the flash stops everything for a moment. `FLASH`: could not be saved. The settings stay when another firmware is loaded.

### Connecting
TCP port 47902. The connection is locked:
```
< LOCKED 1 LIN-1A2B <nonce>                    32 hex digits, new each time
> UNLOCK <own nonce> <proof of the PC>         32 and 64 hex digits, small letters
< OK UNLOCK <proof of the adapter>
```
From here on everything is as over USB, beginning with `HELLO`; only `NET`, `WIFI` and `KEY` are not there.

- Proof = HMAC-SHA256 with the 16 bytes of the key over the text `PC <name> <nonce> <own nonce>`; that of the adapter begins with `LIN` instead of `PC`. The PC should check it: then it knows that it talks to its own adapter.
- `ERR UNLOCK KEY`, `SYNTAX`: refused and closed. `BUSY`: another PC is connected and has sent something in the last 2 s; later its place is taken over.
- 5 s to unlock; an open connection that is silent for 5 s is closed.
- The lock says who may use the bus. The lines after it are neither encrypted nor signed: do not use it in a network where somebody could be in between.

UDP port 47902: `LIN?` (also as a broadcast) is answered with `LIN! <name> <model> <firmware> <TCP port>`.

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
`VERSION` · `SYNTAX` · `RANGE` · `STATE` (no `HELLO`, no `OPEN`, or the table runs) · `ROLE` (not for this role) · `UNKNOWN` (no `FRAME`, no `PUB`, empty table) · `FULL` · `BUSY` · `FLASH`

## Example: two seats for an ECU that is the master
```
> HELLO 2 CANStudio
< WELCOME 2 PICO2W 0.6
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
