"""Offline tests compiling the real stop guard against local ArduinoJson headers.

Run: python -m unittest tests.stop_guard -v
Requires g++ (or CXX) and existing .pio/libdeps ArduinoJson headers.
No gateway connection, firmware upload, or package installation is performed.
"""

from __future__ import annotations

import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]


class TestStopGuard(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        compiler = shlex.split(os.environ.get("CXX", "g++"))
        if not compiler or not shutil.which(compiler[0]):
            raise RuntimeError("Native C++ compiler missing; put g++ on PATH or set CXX.")
        configured = os.environ.get("ARDUINOJSON_INCLUDE")
        headers = (
            [Path(configured) / "ArduinoJson.h"] if configured else
            sorted((ROOT / ".pio" / "libdeps").glob("*/ArduinoJson/src/ArduinoJson.h"))
        )
        if not headers or not headers[0].is_file():
            raise RuntimeError(
                "ArduinoJson headers missing; use existing PlatformIO libdeps "
                "or set ARDUINOJSON_INCLUDE to the library's src directory."
            )
        cls.temp = tempfile.TemporaryDirectory(prefix="wallbox-stop-guard-")
        cls.addClassCleanup(cls.temp.cleanup)
        cls.binary = Path(cls.temp.name) / (
            "stop_guard.exe" if os.name == "nt" else "stop_guard"
        )
        sanitize = (["-fsanitize=undefined,address", "-fno-sanitize-recover=all", "-g"]
                    if os.environ.get("WALLBOX_SANITIZE") == "1" else [])
        command = compiler + sanitize + [
            "-std=c++11", "-Wall", "-Wextra", "-Werror",
            "-I", str(ROOT / "tests" / "native"),
            "-I", str(ROOT / "include"),
            "-I", str(headers[0].parent),
            str(ROOT / "src" / "wb_stop_guard.cpp"),
            str(ROOT / "tests" / "native" / "stop_guard_main.cpp"),
            "-o", str(cls.binary),
        ]
        result = subprocess.run(command, capture_output=True, text=True, timeout=120)
        if result.returncode:
            raise RuntimeError(f"Native guard build failed:\n{result.stdout}{result.stderr}")

    def check_reply(self, reply, started, recent=False, legacy=False):
        for kind in ("start", "stop"):
            with self.subTest(reply=reply, kind=kind, recent=recent, legacy=legacy):
                result = subprocess.run(
                    [str(self.binary), kind, str(int(recent)), str(int(legacy)), reply],
                    capture_output=True, text=True, check=True, timeout=10,
                )
                verdict, detection = result.stdout.strip().split()
                if recent:
                    expected = "skip"
                elif legacy:
                    expected = "send"
                elif started is None:
                    expected = "unreadable"
                else:
                    expected = "skip" if (kind == "start") == started else "send"
                self.assertEqual(verdict, expected)
                self.assertEqual(detection, "started" if started else "not-started")

    def test_valid_status(self):
        for st in (0, 1, 2, 3, 4, 5, 18):
            for power in ("", ',"cp":0'):
                self.check_reply(f'{{"r":{{"st":{st}{power}}}}}', st in (1, 2))

    def test_power_detection_and_boundary(self):
        for power, started in (
            ("0", False), ("0.4999", False),
            ("0.4999999701976776", False),  # float immediately below 0.5
            ("0.5", True), ("0.5000000596046448", True),
            ("0.5001", True), ("1", True), ("2.61", True),
        ):
            self.check_reply(f'{{"r":{{"st":4,"cp":{power}}}}}', started)

    def test_empty_and_malformed_responses(self):
        for reply in ("", " ", "not JSON", "{", '{"r":{"st":4}', '{"r":'):
            self.check_reply(reply, None)

    def test_error_responses(self):
        for reply in (
            '{"error":{"code":6}}',
            '{"error":{"code":6},"r":{"st":4,"cp":0}}',
            '{"error":{"code":6},"r":{"st":1}}',
            '{"error":"rejected","r":{"st":4}}',
            '{"error":{},"r":{"st":4}}',
            '{"error":[],"r":{"st":4}}',
            '{"error":false,"r":{"st":4}}',
            '{"error":0,"r":{"st":1}}',
        ):
            self.check_reply(reply, None)

    def test_null_error_with_valid_state(self):
        # Compatibility cases, not captured responses from a physical charger.
        for st in (1, 2, 4):
            for power in ("", ',"cp":0', ',"cp":0.4999', ',"cp":0.5', ',"cp":2.61'):
                started = st in (1, 2) or power in (',"cp":0.5', ',"cp":2.61')
                self.check_reply(
                    f'{{"id":42,"error":null,"r":{{"st":{st}{power}}}}}', started
                )

    def test_null_error_does_not_validate_missing_or_invalid_state(self):
        for reply in (
            '{"error":null}', '{"error":null,"r":null}',
            '{"error":null,"r":[]}', '{"error":null,"r":{}}',
            '{"error":null,"r":{"cp":2.61}}',
            '{"error":null,"r":{"st":null}}',
            '{"error":null,"r":{"st":"4"}}',
            '{"error":null,"r":{"st":4,"cp":null}}',
            '{"error":null,"r":{"st":4,"cp":"0"}}',
            '{"error":null,"r":{"st":4}',
        ):
            self.check_reply(reply, None)

    def test_missing_or_invalid_response_object(self):
        for reply in (
            "null", "[]", "1", '{"st":4}', '{}', '{"r":null}',
            '{"r":[]}', '{"r":"status"}', '{"r":4}', '{"r":true}',
        ):
            self.check_reply(reply, None)

    def test_missing_or_invalid_status(self):
        for fields in (
            "", '"cp":0', '"cp":2.61', '"st":null', '"st":"4"',
            '"st":true', '"st":4.5', '"st":-1', '"st":{}', '"st":[]',
            '"st":2147483648', '"st":"1","cp":2.61',
        ):
            self.check_reply(f'{{"r":{{{fields}}}}}', None)

    def test_invalid_power_is_not_silently_zero(self):
        for st in (1, 4):
            for power in ("null", '"0"', "true", "{}", "[]", "-0.1", "1e100"):
                self.check_reply(f'{{"r":{{"st":{st},"cp":{power}}}}}', None)

    def test_recent_command_suppression(self):
        for reply, started in (
            ('{"r":{"st":1}}', True), ('{"r":{"st":2}}', True),
            ('{"r":{"st":4,"cp":0}}', False),
            ("", None), ('{"error":{"code":6}}', None),
        ):
            self.check_reply(reply, started, recent=True)

    def test_legacy_pulsar_keeps_windows_only(self):
        for reply, started in (
            ('{"r":{"st":2}}', True), ('{"r":{"st":4}}', False),
            ("", None), ('{"error":{"code":6}}', None),
        ):
            self.check_reply(reply, started, legacy=True)
            self.check_reply(reply, started, recent=True, legacy=True)


if __name__ == "__main__":
    unittest.main()
