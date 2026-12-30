"""Verify the browser demo can run beside a connected board and saved rides."""

import os
import subprocess
import sys
import unittest
from pathlib import Path


class DemoTest(unittest.TestCase):
    def test_simulated_ride_avoids_hardware_and_persistent_records(self):
        # Both managers read the launch mode when the process starts.
        script = """
from pathlib import Path
from unittest.mock import patch
import tally_manager as records
from serial_manager import SerialManager

assert Path(records.ACTIVE_FILE).parent != Path(records.CONFIG_FILE).parent
assert Path(records.DRIVER_FILE).parent == Path(records.HISTORY_FILE).parent == Path(records.ACTIVE_FILE).parent

packets = []
link = SerialManager(on_telemetry=packets.append)
link.running = True
with patch.object(link, "_auto_detect_port") as detect, patch("serial.Serial") as connect:
    with patch("time.sleep", side_effect=lambda _: link.stop()):
        link._run_loop()
    detect.assert_not_called()
    connect.assert_not_called()
assert packets[0]["simulated"] is True
"""
        subprocess.run(
            [sys.executable, "-c", script],
            cwd=Path(__file__).resolve().parents[1] / "processor",
            env={**os.environ, "LAKBAY_SIMULATE": "1"},
            check=True,
            timeout=10,
        )
