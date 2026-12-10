"""Offline tests of production BAPI correlation and MQTT transport metadata.

Uses existing ArduinoJson/PubSubClient dependencies; no broker or hardware.
"""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class TestCommunicationGuard(unittest.TestCase):
    def compile_run(self, sources, includes, defines=()):
        compiler = shlex.split(os.environ.get("CXX", "g++"))
        if not compiler or not shutil.which(compiler[0]):
            self.fail("Native C++ compiler missing")
        with tempfile.TemporaryDirectory(prefix="wallbox-communication-") as temp:
            binary = Path(temp) / ("test.exe" if os.name == "nt" else "test")
            command = compiler + ["-std=c++11", "-Wall", "-Wextra", "-Werror"]
            if os.environ.get("WALLBOX_SANITIZE") == "1":
                command += ["-fsanitize=undefined,address", "-fno-sanitize-recover=all", "-g"]
            command += list(defines)
            for include in includes:
                command += ["-I", str(include)]
            command += [str(ROOT / source) for source in sources] + ["-o", str(binary)]
            build = subprocess.run(command, capture_output=True, text=True, timeout=120)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_bapi_response_correlation(self):
        configured = os.environ.get("ARDUINOJSON_INCLUDE")
        headers = ([Path(configured)] if configured else
                   sorted((ROOT / ".pio" / "libdeps").glob("*/ArduinoJson/src")))
        self.assertTrue(headers, "Existing ArduinoJson dependency required")
        self.compile_run(
            ["src/bapi.cpp", "tests/native/bapi_correlation_main.cpp"],
            [ROOT / "tests/native", ROOT / "include", headers[0]],
            ["-Wno-error=deprecated-declarations"],
        )

    def test_session_observation(self):
        configured = os.environ.get("ARDUINOJSON_INCLUDE")
        headers = ([Path(configured)] if configured else
                   sorted((ROOT / ".pio" / "libdeps").glob("*/ArduinoJson/src")))
        self.assertTrue(headers, "Existing ArduinoJson dependency required")
        self.compile_run(
            ["src/wb_session_observation.cpp", "src/wb_stop_guard.cpp",
             "src/wb_power_boost.cpp", "tests/native/session_observation_main.cpp"],
            [ROOT / "tests/native", ROOT / "include", headers[0]],
        )

    def test_real_pubsubclient_retained_commands_and_reconnect(self):
        libraries = sorted((ROOT / ".pio" / "libdeps").glob("*/PubSubClient/src"))
        self.assertTrue(libraries, "Existing PubSubClient dependency required")
        self.compile_run(
            [libraries[0] / "PubSubClient.cpp", "tests/native/mqtt_transport_main.cpp"],
            [ROOT / "tests/native/mqtt", ROOT / "include", libraries[0]],
            ["-DESP32", "-Wno-error=sign-compare"],
        )
