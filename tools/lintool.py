#!/usr/bin/env python3
"""lintool.py - tries the LIN adapter without CANStudio.

    python tools/lintool.py check             USB and firmware; needs only the Pico
    python tools/lintool.py wire              transceiver, 12 V and wiring; no other node needed
    python tools/lintool.py monitor           shows what is on the bus
    python tools/lintool.py slave             plays SeatDrv and SeatPass for an ECU that is the master
    python tools/lintool.py master            plays SRS and SeatDrv for an ECU that is a slave
    python tools/lintool.py terminal          type the commands of docs/PROTOCOL.md yourself

The adapter is found by itself; --port COM7 if not. Needs: pip install pyserial
The frames are those of the SafeCar network (examples/SafeCar_LIN.ldf)."""
import argparse
import queue
import sys
import threading
import time

try:
    import serial
    from serial.tools import list_ports
except ImportError:
    sys.exit("pyserial is missing: pip install pyserial")

FRAMES = {0x10: ("SRS_LampCmd", 2), 0x11: ("SRS_ChimeCmd", 1), 0x12: ("SRS_ZeroCalibCmd", 1),
          0x20: ("SeatDrv_Status", 2), 0x21: ("SeatPass_Status", 4), 0x22: ("SeatDrv_Keys", 1)}
NORMAL = ["10 10", "20 10", "21 10", "- 10 11,12", "22 10"]          # the table of the LDF; bits without a signal are 1
EVENTS = ("RX", "WAKEUP", "ASLEEP", "CONFLICT", "NOBUS", "LOST")


class AdapterError(Exception):
    pass


class Adapter:
    """One thread reads; answers and events are told apart by their first word."""

    def __init__(self, port):
        self.port = serial.Serial(port, 115200, timeout=0.1)
        self.answers, self.events = queue.Queue(), queue.Queue()
        self.lock = threading.Lock()
        self.alive = True
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        buf = b""
        while self.alive:
            try:
                buf += self.port.read(max(1, self.port.in_waiting))
            except (serial.SerialException, OSError, TypeError):
                self.alive = False
                return
            *lines, buf = buf.split(b"\n")
            for line in lines:
                text = line.decode("ascii", "replace").strip()
                word = text.split(" ")[0]
                (self.events if word in EVENTS else self.answers).put(text)

    def ask(self, line, timeout=2.0):
        with self.lock:
            self.port.write(line.encode("ascii") + b"\n")
            try:
                answer = self.answers.get(timeout=timeout)
            except queue.Empty:
                raise AdapterError("no answer to " + line) from None
        if answer.startswith("ERR"):
            raise AdapterError("%s -> %s" % (line, answer))
        return answer

    def keep_alive(self):
        def ping():
            while self.alive:
                try:
                    self.ask("PING")
                except (AdapterError, serial.SerialException, OSError):
                    pass
                time.sleep(0.5)
        threading.Thread(target=ping, daemon=True).start()

    def hello(self):
        self.port.write(b"\n")               # ends a half line of a program before us
        time.sleep(0.2)
        while not self.answers.empty():
            self.answers.get()
        return self.ask("HELLO 2 lintool")

    def open(self, role, baud=19200):
        self.ask("OPEN %d %s" % (baud, role))
        for i, (_, size) in FRAMES.items():
            self.ask("FRAME %02X %d E" % (i, size))

    def close(self):
        try:
            self.ask("CLOSE")
        except (AdapterError, serial.SerialException, OSError):
            pass
        self.alive = False


def find_port():
    ports = [p for p in list_ports.comports() if (p.vid, p.pid) == (0x2E8A, 0x0009)]
    if not ports:
        sys.exit("No adapter found. Is the Pico plugged in, with the firmware on it? Otherwise give --port.")
    return ports[0].device


def show(event):
    w = event.split(" ")
    if w[0] == "RX":
        name = FRAMES[int(w[2], 16)][0] if w[2] != "-" and int(w[2], 16) in FRAMES else ""
        print("%10.3f  %-2s %-17s %-7s %s  %s" % (int(w[1]) / 1e6, w[2], name, w[4], w[5], w[6]))
    elif w[0] == "NOBUS":
        print("%10.3f  the adapter does not hear itself: 12 V? SLP_N high? TX and RX the right way round?" % (int(w[1]) / 1e6))
    else:
        print("           %s" % event)


def show_all(a, seconds):
    end = time.time() + seconds if seconds else None
    try:
        while a.alive and (end is None or time.time() < end):
            try:
                show(a.events.get(timeout=0.2))
            except queue.Empty:
                pass
    except KeyboardInterrupt:
        pass


def check(a, args):
    t = time.perf_counter()
    for _ in range(100):
        a.ask("PING")
    print("USB is fine: 100 questions and answers in %.0f ms" % (1000 * (time.perf_counter() - t)))
    return 0


def wire(a, args):
    """Sends headers and listens to itself: what goes out must come back through the transceiver."""
    a.open("MASTER")
    a.ask("SLOT 1 3D 20")                    # nobody answers 3D unless asked for it before
    a.ask("RUN 1")
    time.sleep(1.2)                          # listens for 0.5 s, wakes the bus up, 0.1 s, then the headers
    a.ask("RUN 0")
    events = []
    while not a.events.empty():
        events.append(a.events.get())
    if any(e.startswith("CONFLICT") for e in events):
        print("There is a master on this bus already: the receiving side works. Use monitor or slave.")
        return 0
    if any(e.startswith("NOBUS") for e in events):
        print("FAILED: the adapter does not hear itself. Check, in this order: 12 V at the transceiver, common ground,\n"
              "SLP_N high, TXD to GP4 and RXD to GP5 (not crossed), LIN not shorted to ground.")
        return 1
    if sum(" 3D " in e for e in events) >= 20:
        print("Transceiver and wiring are fine: %d headers sent and heard again." % sum(" 3D " in e for e in events))
        return 0
    print("FAILED: something disturbs the bus:")
    for e in events[:10]:
        show(e)
    return 1


def monitor(a, args):
    a.open("MON")
    show_all(a, args.seconds)
    return 0


def slave(a, args):
    a.open("SLAVE")
    a.ask("PUB 20 7D%02X" % 120)             # latched, 120 mm
    a.ask("PUB 21 6D5EFDFF")                 # latched, adult, 70 kg
    a.ask("PUB 22 F8")
    show_all(a, args.seconds)
    return 0


def master(a, args):
    a.open("MASTER")
    a.ask("PUB 10 80F0")
    a.ask("PUB 20 7D%02X" % 120)
    a.ask("PUB 22 F8")
    for slot in NORMAL:
        a.ask("SLOT 1 " + slot)
    a.ask("RUN 1")
    show_all(a, args.seconds)
    a.ask("SLEEP")
    time.sleep(0.1)
    while not a.events.empty():
        show(a.events.get())
    return 0


def terminal(a, args):
    print("Commands: docs/PROTOCOL.md. An empty line ends.")

    def printer():
        while a.alive:
            try:
                print("<", a.events.get(timeout=0.2))
            except queue.Empty:
                pass
    threading.Thread(target=printer, daemon=True).start()
    for line in sys.stdin:
        line = line.rstrip("\r\n")
        if not line:
            break
        try:
            print("<", a.ask(line))
        except AdapterError as e:
            print("<", e)
    return 0


def main():
    commands = {f.__name__: f for f in (check, wire, monitor, slave, master, terminal)}
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("command", choices=commands)
    p.add_argument("--port")
    p.add_argument("--seconds", type=float, default=0, help="monitor, slave, master: stop after this time (default: Ctrl+C)")
    args = p.parse_args()
    try:
        a = Adapter(args.port or find_port())
    except serial.SerialException as e:
        sys.exit("%s\nIs the port open in another program?" % e)
    try:
        print(a.hello())
        a.keep_alive()
        return commands[args.command](a, args)
    except AdapterError as e:
        print("FAILED:", e)
        return 1
    finally:
        a.close()


if __name__ == "__main__":
    sys.exit(main())
