"""Offline tests of the observation, START readiness and command results.

Compiles production admission, guards, Power Boost and observation sources
against the native WallboxBLE shim. Charger replies are simulated.

Run: python -m unittest tests.session_readiness -v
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
    "src/wb_stop_guard.cpp", "src/wb_resume_guard.cpp", "src/wb_cmd.cpp",
    "src/wb_charge_control.cpp", "src/wb_power_boost.cpp",
    "src/wb_power_boost_control.cpp", "src/wb_session_observation.cpp",
    "src/wb_session_control.cpp", "src/wb_command_result.cpp",
    "src/wb_charging_command.cpp",
    "tests/native/session_readiness_main.cpp",
)


class TestSessionReadiness(unittest.TestCase):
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
        cls.temp = tempfile.TemporaryDirectory(prefix="wallbox-readiness-")
        cls.addClassCleanup(cls.temp.cleanup)
        cls.binary = Path(cls.temp.name) / (
            "session_readiness.exe" if os.name == "nt" else "session_readiness"
        )
        # WALLBOX_SANITIZE=1 adds UBSan/ASan (fails on any report).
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
            raise RuntimeError(f"Native readiness build failed:\n{result.stdout}{result.stderr}")

    def run_binary(self, *args):
        return subprocess.run([str(self.binary), *args], capture_output=True,
                              text=True, timeout=10)

    def test_scenarios(self):
        for scenario in (
            "sources", "publication", "reconnect", "session-states",
            "stop-visible-before-ready", "recent-start", "unresolved-and-recovery",
            "pending-stop", "power-boost", "existing-fields", "command-payloads",
            "command-results", "dispatch-commitment", "resume-readiness",
            "mqtt-routing", "failed-poll-readiness",
        ):
            with self.subTest(scenario=scenario):
                result = self.run_binary(scenario)
                self.assertEqual(result.returncode, 0,
                                 f"{scenario} failed:\n{result.stdout}{result.stderr}")

    def test_worst_case_serialized_sizes(self):
        result = self.run_binary("sizes")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        print("\n" + result.stdout.strip())

    def test_unknown_scenario_is_not_silently_passed(self):
        self.assertEqual(self.run_binary("no-such-scenario").returncode, 2)


if __name__ == "__main__":
    unittest.main()
