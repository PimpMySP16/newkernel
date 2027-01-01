"""The touch strip reader (userspace/touch-strip), compiled for the host.

touch-strip.c runs it against a model of the AD7147, of its INT line and of spidev, in virtual time: the arithmetic against
answers of stock's published code, a sleep until each scan, and lost signals, late reads, a chip that stops, the
calibration rule and the values without a finger. Nothing here says how the real chip and line behave.
"""
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
CC = shutil.which("cc")


@unittest.skipUnless(sys.platform == "linux" and CC, "needs Linux and a C compiler")
class TouchStrip(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.scratch = tempfile.TemporaryDirectory(prefix="touch-strip-")
        cls.addClassCleanup(cls.scratch.cleanup)
        cls.program = Path(cls.scratch.name) / "touch-strip"
        subprocess.run([CC, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-parentheses", "-D_GNU_SOURCE",
                        "-fsanitize=undefined", "-fno-sanitize-recover=all", HERE / "touch-strip.c", "-o", cls.program], check=True)

    def case(self, name):
        ran = subprocess.run([self.program, name], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=60)
        self.assertEqual((ran.returncode, ran.stdout), (0, f"OK {name}\n"))

    def test_arithmetic_is_that_of_stock(self):
        self.case("arithmetic")

    def test_sleeps_until_each_scan(self):
        self.case("signal")

    def test_a_late_reader_goes_on(self):
        self.case("late")

    def test_a_lost_signal_costs_one_wait(self):
        self.case("faults")

    def test_a_chip_that_stops_or_is_not_set_up(self):
        self.case("stopped")

    def test_calibration_rule(self):
        self.case("calibration")

    def test_no_report_waits_for_the_idle_values(self):
        self.case("idle")

    def test_timeout_and_timed_reading(self):
        self.case("timeout")


if __name__ == "__main__":
    unittest.main()
