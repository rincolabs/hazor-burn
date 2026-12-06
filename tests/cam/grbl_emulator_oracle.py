#!/usr/bin/env python3
"""MeerK40t GRBL-parser oracle (CAM-ARCHITECTURE.md Sec E.1, test target only).

Feeds a G-code file (as produced by Hazor's GrblCompiler) through
MeerK40t's OWN G-code parser (meerk40t.grbl.gcodejob.GcodeJob) and prints
the sequence of rapid moves and cut points it decoded, in work-space
micrometres. This is the DECODE half of the round-trip test
(`grbl_emulator_roundtrip`, Phase 1 step 16): GrblCompiler produces the
G-code (encode); this script is an independent implementation -- code
Hazor did not write -- deciding what those bytes mean. A match is what
makes the round trip meaningful instead of circular.

Test-only tooling: never imported by Hazor, never ships, never touches
hardware. Spawned by tests/unit/test_grblemulator.cpp via QProcess; its
stdout is parsed there. Requires the vendored checkout at
tmp/meerk40t/meerk40t-main (gitignored, cloned per CAM-ARCHITECTURE.md's
own evidence-base note) -- the C++ test skips gracefully if it or python3
is missing.

Usage: grbl_emulator_oracle.py <gcode-file>
Prints one line per driver call observed:
  RAPID x_um y_um
  CUT   x1_um y1_um x2_um y2_um ...   (one PlotCut's points, in order)
  HOME
"""
import sys
from pathlib import Path

_MEERK40T_ROOT = Path(__file__).resolve().parents[2] / "tmp" / "meerk40t" / "meerk40t-main"
sys.path.insert(0, str(_MEERK40T_ROOT))

from meerk40t.core.units import UNITS_PER_MM  # noqa: E402
from meerk40t.grbl.gcodejob import GcodeJob  # noqa: E402


def _um(native_units):
    return round(native_units / UNITS_PER_MM * 1000.0)


class _FakeDriver:
    """Records every call GcodeJob makes, in work-space micrometres.

    This is the duck-typed "driver" interface CAM-ARCHITECTURE.md Sec B.11
    explicitly warns against PORTING into Hazor's C++ -- using it here,
    in throwaway Python test tooling that drives MeerK40t's own code, is
    the opposite of that: it is the cheapest way to get an independent
    second opinion on what the G-code means.
    """

    def __init__(self):
        self.calls = []

    def rapid_mode(self):
        pass

    def plot_start(self):
        pass

    def move_abs(self, x, y):
        self.calls.append(("RAPID", _um(x), _um(y)))

    def plot(self, plotcut):
        points = [(_um(x), _um(y)) for x, y in plotcut._points]
        self.calls.append(("CUT", points))

    def home(self):
        self.calls.append(("HOME",))

    def wait(self, t):
        pass

    def set(self, key, value):
        pass

    def axis(self, axis, value):
        pass


class _IdentityMatrix:
    """units_to_device_matrix stub -- identity. PlotCut's points stay in
    GcodeJob's own native scale; _um() above converts back, so no matrix
    math is needed here at all."""

    @staticmethod
    def transform_point(point):
        return point


def main():
    if len(sys.argv) != 2:
        print("usage: grbl_emulator_oracle.py <gcode-file>", file=sys.stderr)
        return 2

    gcode_path = Path(sys.argv[1])
    driver = _FakeDriver()
    job = GcodeJob(driver=driver, units_to_device_matrix=_IdentityMatrix())

    for line in gcode_path.read_text().splitlines():
        line = line.strip()
        if not line:
            continue
        job.write(line)
        # GRBLEmulator.write() falls back to job.execute(None) when there
        # is no spooler (AttributeError) -- mirrored here directly since
        # there is no device/spooler object in this harness at all.
        job.execute(None)

    for call in driver.calls:
        if call[0] == "RAPID":
            print(f"RAPID {call[1]} {call[2]}")
        elif call[0] == "HOME":
            print("HOME")
        elif call[0] == "CUT":
            coords = " ".join(f"{x} {y}" for x, y in call[1])
            print(f"CUT {coords}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
