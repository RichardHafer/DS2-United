"""Exercise native control and UDP workers together against the real local services."""
from pathlib import Path
import subprocess
import sys
import threading
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from relay_control import RelayControl
from server import Directory, Server
from transport_relay.relay import Directory as RelayDirectory, Server as RelayServer


class NativeRelayTests(unittest.TestCase):
    executable = Path(__file__).resolve().parents[2] / "build" / "coop_master_relay_tests.exe"
    explicit_executable = False

    def test_native_admission_and_frozen_match(self):
        if not self.explicit_executable and not self.executable.is_file():
            self.skipTest("Build scripts/build_master_relay_tests.cmd or pass the executable path")
        self.assertTrue(self.executable.is_file(), "Build scripts/build_master_relay_tests.cmd first")
        relay = RelayDirectory()
        with RelayServer(directory=relay) as udp:
            control = RelayControl(relay, udp.address, enabled=True)
            directory = Directory(relay_control=control)
            with Server(("127.0.0.1", 0), directory) as http:
                worker = threading.Thread(target=http.serve_forever, daemon=True)
                worker.start()
                try:
                    result = subprocess.run([str(self.executable), f"http://127.0.0.1:{http.server_port}"],
                                            capture_output=True, text=True, timeout=25)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    self.assertIn("native WinHTTP + U2RL", result.stdout)
                    self.assertFalse(directory.lobbies)
                    self.assertFalse(directory.reservations)
                    self.assertFalse(relay.rooms)
                finally:
                    http.shutdown()
                    worker.join(timeout=3)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        NativeRelayTests.executable = Path(sys.argv.pop(1)).resolve()
        NativeRelayTests.explicit_executable = True
    unittest.main()
