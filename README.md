# LIN adapter on a Raspberry Pi Pico 2 W

Connects a PC to a LIN bus over USB. It is a **monitor**, a **slave** or a **master**: the PC (CANStudio, or `tools/lintool.py`) sends the data and the schedule table, the Pico does what must be in time.

```
PC ── USB (COM port) ── Pico 2 W ── TJA1021 ══ LIN ══ ECU
```

**State:** version 0.3. Tested on the PC with a bus that is simulated bit by bit; **not yet tried on a real Pico or a real bus**.

## 1. Wiring
| Pico 2 W | TJA1021 | |
|---|---|---|
| GP4, pin 6 | TXD | |
| GP5, pin 7 | RXD | **must be pulled up to 3.3 V, not 5 V**: measure it before you connect it |
| GP6, pin 9 | SLP_N | on some modules: SLP, EN |
| GND, pin 8 | GND | also the ground of the 12 V supply and of the ECU |
| – | VBAT | 12 V; 5 V from USB is not enough |
| – | LIN | to the LIN pin of the other node |

- The chip must be a TJA1021**/20** for 19200 baud; the /10 only reaches about 10400.
- Exactly one node, the master, has 1 kΩ in series with a diode from 12 V to LIN. Some modules have it behind a jumper.

## 2. Firmware
Hold BOOTSEL, plug the Pico in, copy `lin_adapter.uf2` to the drive that appears. It comes back as a COM port. The next time BOOTSEL is not needed: open the port with 1200 baud, and the drive is there.

`lin_adapter.uf2` is an artifact of each CI run on GitHub (Actions → latest run → Artifacts). Or build it:

```
git clone -b 2.2.0 https://github.com/raspberrypi/pico-sdk.git
git -C pico-sdk submodule update --init lib/tinyusb lib/cyw43-driver
cmake -S . -B build -G Ninja -DPICO_SDK_PATH=<path>/pico-sdk
cmake --build build                    # build/lin_adapter.uf2
```
Needs CMake, Ninja, `arm-none-eabi-gcc` and a C++ compiler of the PC for picotool. On Windows, the *Raspberry Pi Pico* extension of VS Code installs all of that.

### The LED
| LED | |
|---|---|
| one short flash every 2 s | ready, no program has opened the channel |
| slow blinking | channel open, nothing on the bus, or the bus sleeps |
| fast flicker | good frames |
| two flashes, pause | damaged frames, a second master, or nobody answers |
| three flashes, pause | the adapter does not hear itself: 12 V, SLP_N, TXD/RXD, LIN shorted to ground |
| always on or always off | no power, no firmware, or it hangs |

## 3. First steps
```
pip install pyserial
python tools/lintool.py check          # only the Pico and USB
python tools/lintool.py wire           # + transceiver and 12 V, no other node
python tools/lintool.py monitor        # + ECU
python tools/lintool.py slave          # plays SeatDrv and SeatPass
python tools/lintool.py master         # plays SRS and SeatDrv
```

## 4. How it is built
| | |
|---|---|
| `src/lin/lin.c` | the LIN channel: headers, responses, schedule, sleep. Knows no chip |
| `src/lin/led.c` | what the LED shows |
| `src/lin/proto.c` | the lines of [docs/PROTOCOL.md](docs/PROTOCOL.md) |
| `src/pico/` | UART and pins, USB, the two loops |
| `test/` | bus simulation, tests, `lin_sim` |
| `tools/lintool.py` | tries the adapter without CANStudio |

- **Core 1 only looks after the wire**, without interrupts; core 0 has USB. So USB can never delay a response.
- **What we send comes back.** LIN is one wire, so the adapter works on received bytes only, its own included. That shows a second node that talks at the same time, and a missing 12 V supply.
- **The break is made at the pin** (output override), not with the UART: exact length, and the receiver goes on.
- **A response starts 1.5 bits after the header** and is a copy of the data: a new `PUB` never mixes with a frame that is going out.

## 5. Tests
```
cmake -S . -B build-pc -DPC=ON && cmake --build build-pc && ctest --test-dir build-pc
LIN_SIM=build-pc/lin_sim python3 test/test_tool.py          # Linux
```
`lin_sim` is the adapter without hardware (Linux, macOS): the same code behind a pseudo terminal, `lin_sim srs` or `lin_sim seatpass` with an ECU on its bus.

## 6. Not done
Wi-Fi, errors on purpose (`FAULT`), diagnostics (LinTp), event-triggered frames, a correction of the baud rate from the sync byte (Pico and ECU both have crystals).
