# LIN adapter on a Raspberry Pi Pico 2 W

Connects a PC to a LIN bus over USB or Wi-Fi. It is a **monitor**, a **slave** or a **master**: the PC (CANStudio, or `tools/lintool.py`) sends the data and the schedule table, the Pico does what must be in time.

```
PC ── USB (COM port) or Wi-Fi ── Pico 2 W ── TJA1021 ══ LIN ══ ECU
```

**State:** version 0.10 (new: handlers of LIN frames answer before the next header; the handlers of CANStudio scripts run in the Pico; jobs, rules and sequences that the Pico runs by itself; changes of inputs are caught by an interrupt with a time of their own, analog values are means over all the time by DMA, 64 KB buffer to the PC, `SET` answers with its time). On a real Pico 2 W with Windows 11, 30 Dec 2026, `tests/hw_pico.py` of CANStudio has passed with 0.10: all pins of section 1b with wires between them, USB, Wi-Fi (joining, lock, settings kept in the flash), and the LIN master with GP4 wired to GP5 instead of a transceiver (worst deviation of a 50 ms period: 2 us). Over Wi-Fi a change of the pins takes 4 ms, and up to 0.3 s when a packet is lost (16 of 2000). With 0.8: a change is noted 9 us after it, pulses of 50 us are all seen, a rule answers after 10 us, a handler of a script after 14 us, new data for a LIN frame is ready 31 us after the frame before at the latest (simulated bus in the chip), and the LIN deviation stays 2 us with 20 kHz at a pin. **Not yet tried: a transceiver and a real LIN wire.**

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

## 1b. Pins for the PC
Besides LIN, the PC can use the other pins: play switches and sensors for an ECU, watch its outputs. They work without a transceiver, and in `lin_adapter_sim.uf2` as well.

This is the usual wiring, the one CANStudio starts with. The firmware does not know it: every pin can be anything, only the analog inputs are fixed to GP26 to GP28.

| Label | GP | Pin of the board | |
|---|---|---|---|
| DO1 .. DO8 | GP8 .. GP15 | 11, 12, 14, 15, 16, 17, 19, 20 | digital out |
| DI1 .. DI7 | GP16 .. GP22 | 21, 22, 24, 25, 26, 27, 29 | digital in |
| PWM1, PWM2 | GP2, GP7 | 4, 10 | PWM out, each with its own frequency |
| AI1 .. AI3 | GP26 .. GP28 | 31, 32, 34 | analog in, 0 to 3.3 V |
| spare | GP0, GP1, GP3 | 1, 2, 5 | |

- **3.3 V only.** 12 V on a pin destroys the Pico. In between belong: for an input a divider (10 kΩ / 3.3 kΩ) and a 3.3 V Zener diode, for an output a transistor.
- About 1 kΩ in series with every digital wire to another 3.3 V board, in case both drive it or one has no power.
- Until a program sets a pin up, it is an open input. A load that must be off then needs a resistor.
- An output goes to its safe value when the program ends or hangs (2 s).
- The ground of every board must be connected.

## 2. Firmware
Hold BOOTSEL, plug the Pico in, copy `lin_adapter.uf2` to the drive that appears. It comes back as a COM port. The next time BOOTSEL is not needed: open the port with 1200 baud, and the drive is there.

`lin_adapter.uf2` is an artifact of each CI run on GitHub (Actions → latest run → Artifacts). Or build it:

```
git clone -b 2.2.0 https://github.com/raspberrypi/pico-sdk.git
git -C pico-sdk submodule update --init lib/tinyusb lib/cyw43-driver lib/lwip
cmake -S . -B build -G Ninja -DPICO_SDK_PATH=<path>/pico-sdk
cmake --build build                    # build/lin_adapter.uf2
```
Needs CMake, Ninja, `arm-none-eabi-gcc` and a C++ compiler of the PC for picotool. On Windows, the *Raspberry Pi Pico* extension of VS Code installs all of that.

### Without a transceiver: `lin_adapter_sim.uf2`
The same firmware with a simulated bus and ECUs inside the chip. Only the USB cable is needed, no pin is used. The PC sees the model `PICO2W-SIM`.

- The PC opens the channel as **master**: the Pico plays both seats. As **slave** or **monitor**: it plays SRS with the table *Normal*.
- It sends every frame that the PC does not send itself, so there is always an answer and never a collision. To see *No response*, use a real bus.
- The weight goes from 60 to 80 kg and back, the position from 100 to 150 mm. The passenger opens the buckle for 3 of 15 seconds.
- SRS switches the belt lamps by what it hears from the seats, also when the PC plays them.

### Wi-Fi
Once over USB: CANStudio → Network Hardware → *Wi-Fi...*, or the commands `WIFI` and `KEY` of [docs/PROTOCOL.md](docs/PROTOCOL.md). After that the Pico only needs power and joins by itself. 2.4 GHz only.

- Nobody gets in without the key that `KEY` hands out over USB. The lines themselves are not encrypted.
- The Wi-Fi password and the key are in the flash, readable for whoever has the Pico in his hands. `WIFI -` deletes the password. Loading another firmware keeps them.
- The timing on the bus does not depend on the Wi-Fi. When the PC is not heard for 2 s, the adapter closes the channel.

### The LED
| LED | |
|---|---|
| a flash every 0.5 s | not connected: no program has opened the channel |
| 2 s on, 0.5 s off | connected, nothing on the bus, or the bus sleeps |
| on | running: good frames |
| 2 s on, 0.5 s off | also: connected, only the pins are used |
| two flashes, pause | damaged frames, a second master, or nobody answers |
| three flashes, pause | the adapter does not hear itself: 12 V, SLP_N, TXD/RXD, LIN shorted to ground |
| always off | no power, no firmware, or it hangs |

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
| `src/io/io.c` | the pins for the PC. Knows no chip |
| `src/lin/proto.c` | the lines of [docs/PROTOCOL.md](docs/PROTOCOL.md) |
| `src/sim/` | simulated bus and ECUs for `lin_adapter_sim.uf2` |
| `src/net/` | the lock of the Wi-Fi connection and its setup. Knows no chip |
| `src/pico/` | UART and pins, USB, Wi-Fi (lwIP), the flash, the two loops |
| `test/` | bus simulation, tests, `lin_sim` |
| `tools/lintool.py` | tries the adapter without CANStudio |

- **Core 1 only looks after the wire**, without interrupts; core 0 has USB and Wi-Fi. So they can never delay a response. The program runs in RAM, so that the big Wi-Fi code cannot push the LIN code out of the flash cache; only what is loaded into the Wi-Fi chip at the start (225 KB) stays in the flash. Interrupts and DMA belong to core 0.
- **What we send comes back.** LIN is one wire, so the adapter works on received bytes only, its own included. That shows a second node that talks at the same time, and a missing 12 V supply.
- **The break is made at the pin** (output override), not with the UART: exact length, and the receiver goes on.
- **A response starts 1.5 bits after the header** and is a copy of the data: a new `PUB` never mixes with a frame that is going out.

## 5. Tests
```
cmake -S . -B build-pc -DPC=ON && cmake --build build-pc && ctest --test-dir build-pc
LIN_SIM=build-pc/lin_sim python3 test/test_tool.py          # Linux
```
`lin_sim` is the adapter without hardware (Linux, macOS): the same code behind a pseudo terminal, `lin_sim srs` or `lin_sim seatpass` with an ECU on its bus, `lin_sim srs net` also over TCP. Its pins are wired in pairs: GP8..14 to GP16..22, GP15 to GP27, GP2 to GP26, GP7 to GP28.

## 6. Not done
Errors on purpose (`FAULT`), diagnostics (LinTp), event-triggered frames, a correction of the baud rate from the sync byte (Pico and ECU both have crystals).
