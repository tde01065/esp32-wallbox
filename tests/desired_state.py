"""Offline tests of the desired-state contract v2 and its executor.

Compiles the production wb_desired, charge control, session observation,
command and Power Boost sources against the native WallboxBLE shim
(tests/native/wb_ble.h). Charger replies are SIMULATED.

Run: python -m unittest tests.desired_state -v
WALLBOX_SANITIZE=1 adds UBSan/ASan (fails on any report).
"""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

SOURCES = (
    "src/wb_desired.cpp", "src/wb_stop_guard.cpp", "src/wb_cmd.cpp",
    "src/wb_charge_control.cpp", "src/wb_charging_command.cpp",
    "src/wb_power_boost.cpp", "src/wb_power_boost_control.cpp",
    "src/wb_session_observation.cpp", "src/wb_session_control.cpp",
    "tests/native/desired_main.cpp",
)

VECTORS = ROOT / "tests" / "contract_v2_vectors.json"


class TestDesiredState(unittest.TestCase):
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
        cls.temp = tempfile.TemporaryDirectory(prefix="wallbox-desired-")
        cls.addClassCleanup(cls.temp.cleanup)
        cls.binary = Path(cls.temp.name) / ("desired.exe" if os.name == "nt" else "desired")
        sanitize = (["-fsanitize=undefined,address", "-fno-sanitize-recover=all", "-g"]
                    if os.environ.get("WALLBOX_SANITIZE") == "1" else [])
        command = compiler + sanitize + [
            "-std=c++11", "-Wall", "-Wextra", "-Werror",
            "-I", str(ROOT / "tests" / "native"),
            "-I", str(ROOT / "include"),
            "-I", str(headers[0]),
        ] + [str(ROOT / source) for source in SOURCES] + ["-o", str(cls.binary)]
        result = subprocess.run(command, capture_output=True, text=True, timeout=180)
        if result.returncode:
            raise RuntimeError(f"Native desired-state build failed:\n{result.stdout}{result.stderr}")

    def run_binary(self, *args):
        return subprocess.run([str(self.binary), *args], capture_output=True,
                              text=True, timeout=10)

    def assert_passes(self, *args):
        result = self.run_binary(*args)
        self.assertEqual(result.returncode, 0, f"{args}:\n{result.stdout}{result.stderr}")
        return result

    def test_parse_accept_lease_decide_and_observation(self):
        self.assert_passes()

    def test_contract_vectors(self):
        result = self.assert_passes("vectors", str(VECTORS))
        self.assertGreaterEqual(result.stdout.count("ok "), 12)

    def test_executor_scenarios(self):
        for scenario in (
            "incident-2026-12-06", "power-boost-cancel", "superseded-positive",
            "repeated-stop", "boot-managed", "link-and-stale", "legacy-paths", "release", "current-evidence", "preread-current",
        ):
            with self.subTest(scenario=scenario):
                self.assert_passes(scenario)

    def test_worst_case_serialized_sizes(self):
        print("\n" + self.assert_passes("sizes").stdout.strip())

    def test_unknown_scenario_is_not_silently_passed(self):
        self.assertEqual(self.run_binary("no-such-scenario").returncode, 2)


if __name__ == "__main__":
    unittest.main()
