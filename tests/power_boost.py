"""Offline tests of typed Power Boost control (wb_power_boost).

Compiles production src/wb_power_boost.cpp, src/wb_power_boost_control.cpp
and the real queue admission in src/wb_charge_control.cpp against the native
WallboxBLE shim. The charger replies are simulated; see
tests/native/power_boost_main.cpp for which behaviour was physically verified.
"""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class TestPowerBoost(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        compiler = shlex.split(os.environ.get("CXX", "g++"))
        if not compiler or not shutil.which(compiler[0]):
            raise RuntimeError("Native C++ compiler missing; put g++ on PATH or set CXX.")
        configured = os.environ.get("ARDUINOJSON_INCLUDE")
        headers = ([Path(configured)] if configured else
                   sorted((ROOT / ".pio" / "libdeps").glob("*/ArduinoJson/src")))
        if not headers or not (headers[0] / "ArduinoJson.h").is_file():
            raise RuntimeError(
                "ArduinoJson headers missing; use existing PlatformIO libdeps "
                "or set ARDUINOJSON_INCLUDE to the library's src directory."
            )
        cls.temp = tempfile.TemporaryDirectory(prefix="wallbox-power-boost-")
        cls.addClassCleanup(cls.temp.cleanup)
        cls.binary = Path(cls.temp.name) / (
            "power_boost.exe" if os.name == "nt" else "power_boost"
        )
        # WALLBOX_SANITIZE=1 adds UBSan/ASan (fails on any report).
        sanitize = (["-fsanitize=undefined,address", "-fno-sanitize-recover=all", "-g"]
                    if os.environ.get("WALLBOX_SANITIZE") == "1" else [])
        command = compiler + sanitize + [
            "-std=c++11", "-Wall", "-Wextra", "-Werror",
            "-I", str(ROOT / "tests" / "native"),
            "-I", str(ROOT / "include"),
            "-I", str(headers[0]),
        ] + [str(ROOT / source) for source in (
            "src/wb_stop_guard.cpp", "src/wb_resume_guard.cpp", "src/wb_cmd.cpp",
            "src/wb_charge_control.cpp", "src/wb_power_boost.cpp",
            "src/wb_power_boost_control.cpp", "src/wb_session_observation.cpp",
            "src/wb_session_control.cpp", "src/wb_command_result.cpp",
            "tests/native/power_boost_main.cpp",
        )] + ["-o", str(cls.binary)]
        result = subprocess.run(command, capture_output=True, text=True, timeout=180)
        if result.returncode:
            raise RuntimeError(f"Native Power Boost build failed:\n{result.stdout}{result.stderr}")

    def run_binary(self, *args):
        return subprocess.run([str(self.binary), *args], capture_output=True,
                              text=True, timeout=10)

    def test_parsing_planning_freshness_and_compatibility(self):
        result = self.run_binary()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_simulated_ble_sequences(self):
        for scenario in (
            "enable-from-disabled", "disable-preserves-limit", "already-satisfied",
            "read", "read-failed-no-write", "invalid-queued-payload", "write-failed",
            "ack-wrong-readback", "limit-mismatch", "disconnect-during-write",
            "disconnect-before-readback", "reconnect-fresh-state", "stop-preempts",
            "charge-interlocks-unaffected",
        ):
            with self.subTest(scenario=scenario):
                result = self.run_binary(scenario)
                self.assertEqual(result.returncode, 0,
                                 f"{scenario} failed:\n{result.stdout}{result.stderr}")

    def test_unknown_scenario_is_not_silently_passed(self):
        self.assertEqual(self.run_binary("no-such-scenario").returncode, 2)


if __name__ == "__main__":
    unittest.main()
