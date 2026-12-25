"""lintool.py against lin_sim, the firmware's code behind a pseudo terminal (Linux). Path of lin_sim: LIN_SIM."""
import os
import subprocess
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "..", "tools", "lintool.py")


class Tool(unittest.TestCase):
    def run_tool(self, ecu, *args):
        sim = subprocess.Popen([os.environ["LIN_SIM"], *ecu], stdout=subprocess.PIPE, text=True)
        try:
            port = sim.stdout.readline().strip()
            r = subprocess.run([sys.executable, TOOL, *args, "--port", port], capture_output=True, text=True, timeout=30)
            self.assertEqual(r.stderr, "")
            return r.returncode, r.stdout
        finally:
            sim.kill()
            sim.wait()
            sim.stdout.close()

    def test_check(self):
        code, out = self.run_tool([], "check")
        self.assertEqual(code, 0)
        self.assertIn("WELCOME 2 SIM", out)

    def test_wire(self):
        code, out = self.run_tool([], "wire")
        self.assertEqual(code, 0, out)
        self.assertIn("wiring are fine", out)
        self.assertIn("a master on this bus already", self.run_tool(["srs"], "wire")[1])

    def test_slave_for_a_master(self):
        _, out = self.run_tool(["srs"], "slave", "--seconds", "1.5")
        self.assertRegex(out, r"10 SRS_LampCmd +OK +BUS  80F0\n.*20 SeatDrv_Status +OK +OWN  7D78\n.*21 SeatPass_Status +OK +OWN  6D5EFDFF\n.*22 SeatDrv_Keys +OK +OWN  F8")
        self.assertNotIn("NORESP", out.split("SeatDrv_Keys", 1)[1])

    def test_monitor(self):
        _, out = self.run_tool(["srs"], "monitor", "--seconds", "1")
        self.assertRegex(out, r"21 SeatPass_Status +NORESP +BUS  -")

    def test_master_for_a_slave(self):
        code, out = self.run_tool(["seatpass"], "master", "--seconds", "1")
        self.assertEqual(code, 0, out)
        self.assertRegex(out, r"21 SeatPass_Status +OK +BUS  6D5EFDFF")
        self.assertIn("ASLEEP", out)


if __name__ == "__main__":
    unittest.main()
