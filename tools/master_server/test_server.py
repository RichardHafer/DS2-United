import concurrent.futures
import threading
import unittest
import subprocess
from pathlib import Path

from client import Client
from server import Directory, Rejected, Server


COMPAT = {"protocol": "united-versus-2", "build": "test", "content": "public-pool-hash", "rules": "casual-v1"}


class DirectoryTests(unittest.TestCase):
    def setUp(self):
        self.now = 100.0
        self.d = Directory(lambda: self.now)
        self.host = self.new_session()
        self.joiner = self.new_session()

    def new_session(self):
        return self.d.dispatch("/v1/session", {})["token"]

    def create(self, **extra):
        args = dict(name="Test lobby", map="mp_bombRun", region="eu", capacity=4, port=27015, compat=COMPAT, phase="waiting")
        args.update(extra)
        return self.d.dispatch("/v1/lobbies/create", args, self.host)

    def reserve(self, lobby, token=None, **extra):
        return self.d.dispatch("/v1/admission/reserve", dict(lobby=lobby, compat=COMPAT) | extra, token or self.joiner)

    def reject(self, code, function):
        with self.assertRaises(Rejected) as context:
            function()
        self.assertEqual(context.exception.status, code)

    def redemption(self, lid, reservation):
        args = {"lobby": lid, "ticket": reservation["ticket"], "endpoint": "127.0.0.1:29015", "machine": 1}
        challenge = self.d.dispatch("/v1/admission/challenge", args, self.host)
        return args | {"challenge": challenge["challenge"], "proof": Client.proof(reservation["proof_key"], challenge["payload"])}

    def test_public_filter_and_endpoint_privacy(self):
        lobby = self.create()["lobby"]
        self.assertIs(lobby["relay_required"], False)
        listing = self.d.dispatch("/v1/lobbies/list", {"compat": COMPAT}, self.joiner)
        self.assertEqual(listing["lobbies"], [lobby])
        self.assertNotIn("endpoint", lobby)
        self.assertNotIn("owner", lobby)
        self.assertEqual(self.d.dispatch("/v1/lobbies/list", {"compat": COMPAT | {"rules": "different"}}, self.joiner)["lobbies"], [])

    def test_relay_required_needs_enabled_operator_adapter_and_boolean(self):
        for invalid in (1, 0, "true", None):
            self.reject(400, lambda: self.create(relay_required=invalid))
        self.reject(404, lambda: self.create(relay_required=True))
        self.assertFalse(self.d.lobbies)
        self.assertIs(self.create(relay_required=False)["lobby"]["relay_required"], False)

    def test_private_password_and_quickplay(self):
        hosted = self.create(password="secret")
        lid, code = hosted["lobby"]["id"], hosted["join_code"]
        self.assertEqual(self.d.dispatch("/v1/lobbies/list", {"compat": COMPAT}, self.joiner)["lobbies"], [])
        self.reject(404, lambda: self.reserve(lid))
        self.reject(403, lambda: self.reserve(lid, join_code=code, password="wrong"))
        self.reject(404, lambda: self.d.dispatch("/v1/quickplay", {"compat": COMPAT, "region": "eu"}, self.joiner))
        ticket = self.reserve(lid, join_code=code, password="secret")
        self.assertEqual(ticket["endpoint"]["lobby_port"], 29015)

    def test_ticket_authority_tamper_single_use_and_departure(self):
        lid = self.create()["lobby"]["id"]
        reservation = self.reserve(lid)
        ticket = reservation["ticket"]
        args = self.redemption(lid, reservation)
        self.reject(403, lambda: self.d.dispatch("/v1/admission/redeem", args, self.joiner))
        self.reject(403, lambda: self.d.dispatch("/v1/admission/redeem", args | {"ticket": ticket + "x"}, self.host))
        self.reject(403, lambda: self.d.dispatch("/v1/admission/redeem", args | {"proof": "forged"}, self.host))
        self.reject(403, lambda: self.d.dispatch("/v1/admission/redeem", args | {"endpoint": "127.0.0.2:29015"}, self.host))
        result = self.d.dispatch("/v1/admission/redeem", args, self.host)
        self.assertTrue(result["admitted"])
        self.assertEqual(self.d.dispatch("/v1/admission/redeem", args, self.host), result)
        self.assertEqual(self.d.lobbies[lid]["players"], 2)
        heartbeat = {"lobby": lid, "departed": [result["client_id"]]}
        for _ in range(2):
            self.assertEqual(self.d.dispatch("/v1/lobbies/heartbeat", heartbeat, self.host)["lobby"]["players"], 1)

    def test_lost_redemption_reply_and_abort(self):
        lid = self.create()["lobby"]["id"]
        reservation = self.reserve(lid)
        args = self.redemption(lid, reservation)
        first = self.d.dispatch("/v1/admission/redeem", args, self.host)
        self.now += 21
        self.assertEqual(self.d.dispatch("/v1/admission/redeem", args, self.host), first)
        self.assertEqual(self.d.lobbies[lid]["players"], 2)
        self.reject(403, lambda: self.d.dispatch("/v1/admission/redeem", args | {"proof": "stolen-ticket"}, self.host))

    def test_guest_cancel_releases_admission_and_preserves_new_generation(self):
        lid = self.create()["lobby"]["id"]
        old = self.reserve(lid)
        args = self.redemption(lid, old)
        accepted = self.d.dispatch("/v1/admission/redeem", args, self.host)
        cancel = {"reservation": old["reservation"]}
        self.reject(403, lambda: self.d.dispatch("/v1/admission/cancel", cancel, self.host))
        self.assertEqual(self.d.lobbies[lid]["players"], 2)
        for _ in range(2):
            self.assertTrue(self.d.dispatch("/v1/admission/cancel", cancel, self.joiner)["cancelled"])
        self.assertEqual(self.d.lobbies[lid]["players"], 1)
        self.assertNotIn(accepted["client_id"], self.d.lobbies[lid]["member_machines"])
        self.reject(409, lambda: self.d.dispatch("/v1/admission/redeem", args, self.host))
        new = self.reserve(lid)
        new_args = self.redemption(lid, new)
        self.d.dispatch("/v1/admission/redeem", new_args, self.host)
        self.d.dispatch("/v1/admission/cancel", cancel, self.joiner)
        self.assertEqual(self.d.lobbies[lid]["players"], 2)
        self.assertEqual(self.d.lobbies[lid]["member_reservations"][accepted["client_id"]], new["reservation"])
        self.assertTrue(self.d.dispatch("/v1/admission/redeem", new_args, self.host)["admitted"])

    def test_cancel_pending_and_after_reply_cache_expiry(self):
        lid = self.create()["lobby"]["id"]
        pending = self.reserve(lid)
        cancel = {"reservation": pending["reservation"]}
        self.reject(403, lambda: self.d.dispatch("/v1/admission/cancel", cancel, self.host))
        for _ in range(2):
            self.assertTrue(self.d.dispatch("/v1/admission/cancel", cancel, self.joiner)["cancelled"])
        reserved = self.reserve(lid)
        self.d.dispatch("/v1/admission/redeem", self.redemption(lid, reserved), self.host)
        for _ in range(5):
            self.now += 30
            self.d.dispatch("/v1/lobbies/heartbeat", {"lobby": lid}, self.host)
        self.assertNotIn(reserved["reservation"], self.d.redeemed)
        cancel = {"reservation": reserved["reservation"]}
        self.reject(403, lambda: self.d.dispatch("/v1/admission/cancel", cancel, self.host))
        self.d.dispatch("/v1/admission/cancel", cancel, self.joiner)
        self.assertEqual(self.d.lobbies[lid]["players"], 1)
        self.assertTrue(self.d.dispatch("/v1/admission/cancel", {"reservation": "unknown-old-generation"}, self.joiner)["cancelled"])
        for _ in range(2):
            self.d.dispatch("/v1/admission/abort", {"lobby": lid, "ticket": reservation["ticket"]}, self.host)
            self.assertEqual(self.d.lobbies[lid]["players"], 1)
        self.reject(409, lambda: self.d.dispatch("/v1/admission/redeem", args, self.host))

    def test_lan_candidate_privacy_and_validation(self):
        def create_session(ip):
            return self.d.dispatch("/v1/session", {}, ip=ip)["token"]
        host_ip, foreign_ip = "198.51.100.2", "198.51.100.3"
        host, local, foreign = create_session(host_ip), create_session(host_ip), create_session(foreign_ip)
        args = dict(name="LAN", map="mp_gov", region="eu", capacity=4, port=27015, compat=COMPAT, phase="waiting")
        for invalid in ("127.0.0.1", "169.254.1.1", "198.51.100.1", "224.0.0.1", "172.32.0.1", "10.00.0.1", "::1"):
            self.reject(400, lambda: self.d.dispatch("/v1/lobbies/create", args | {"lan_ip": invalid}, host, host_ip))
        hosted = self.d.dispatch("/v1/lobbies/create", args | {"lan_ip": "192.168.1.4"}, host, host_ip)
        self.assertNotIn("lan_endpoint", hosted["lobby"])
        reserve = {"lobby": hosted["lobby"]["id"], "compat": COMPAT}
        same = self.d.dispatch("/v1/admission/reserve", reserve, local, host_ip)
        self.assertEqual(same["lan_endpoint"], same["endpoint"] | {"ip": "192.168.1.4"})
        other = self.d.dispatch("/v1/admission/reserve", reserve, foreign, foreign_ip)
        self.assertNotIn("lan_endpoint", other)
        self.reject(401, lambda: self.d.dispatch("/v1/lobbies/list", {"compat": COMPAT}, foreign, host_ip))

    def test_abort_after_reply_cache_expiry_preserves_rejoin(self):
        lid = self.create()["lobby"]["id"]
        old = self.reserve(lid)
        self.d.dispatch("/v1/admission/redeem", self.redemption(lid, old), self.host)
        for _ in range(5):
            self.now += 30
            self.d.dispatch("/v1/lobbies/heartbeat", {"lobby": lid}, self.host)
        self.assertNotIn(old["reservation"], self.d.redeemed)
        self.d.dispatch("/v1/admission/abort", {"lobby": lid, "ticket": old["ticket"]}, self.host)
        self.assertEqual(self.d.lobbies[lid]["players"], 1)
        new = self.reserve(lid)
        self.d.dispatch("/v1/admission/redeem", self.redemption(lid, new), self.host)
        self.d.dispatch("/v1/admission/abort", {"lobby": lid, "ticket": old["ticket"]}, self.host)
        self.assertEqual(self.d.lobbies[lid]["players"], 2)

    def test_expiry_cancel_and_host_loss(self):
        lid = self.create()["lobby"]["id"]
        reservation = self.reserve(lid)
        self.now += 21
        self.reject(409, lambda: self.d.dispatch("/v1/admission/redeem", {"lobby": lid, "ticket": reservation["ticket"]}, self.host))
        reservation = self.reserve(lid)
        self.d.dispatch("/v1/admission/cancel", {"reservation": reservation["reservation"]}, self.joiner)
        self.assertEqual(self.d.public(self.d.lobbies[lid])["available"], 3)
        self.now += 25
        self.reject(404, lambda: self.reserve(lid))

    def test_simultaneous_join_last_slot(self):
        lid = self.create(capacity=2)["lobby"]["id"]
        clients = [self.new_session() for _ in range(8)]
        def reserve(token):
            try:
                return self.reserve(lid, token)["ticket"]
            except Rejected as error:
                self.assertEqual(error.status, 409)
                return None
        with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
            results = list(pool.map(reserve, clients))
        self.assertEqual(sum(r is not None for r in results), 1)

    def test_quickplay_capacity_phase_and_compatibility(self):
        lid = self.create(capacity=4, bots=1)["lobby"]["id"]
        self.reject(409, lambda: self.reserve(lid, compat=COMPAT | {"build": "old"}))
        result = self.d.dispatch("/v1/quickplay", {"compat": COMPAT, "region": "eu", "seats": 2}, self.joiner)
        self.assertEqual(result["lobby"]["available"], 0)
        self.d.dispatch("/v1/lobbies/heartbeat", {"lobby": lid, "phase": "playing"}, self.host)
        self.reject(409, lambda: self.d.dispatch("/v1/admission/redeem", {"lobby": lid, "ticket": result["ticket"]}, self.host))

    def test_validation(self):
        for extra in ({"capacity": True}, {"port": 65000}, {"name": "bad\nname"}, {"bots": 8}, {"compat": {}}):
            self.reject(400, lambda: self.create(**extra))
        self.reject(400, lambda: self.reserve([]))
        self.reject(401, lambda: self.d.dispatch("/v1/lobbies/list", {"compat": COMPAT}, "wrong"))

    def test_http_loopback(self):
        with Server(("127.0.0.1", 0)) as server:
            worker = threading.Thread(target=server.serve_forever, daemon=True)
            worker.start()
            try:
                host = Client(f"http://127.0.0.1:{server.server_port}").connect()
                guest = Client(f"http://127.0.0.1:{server.server_port}").connect()
                lobby = host.request("/v1/lobbies/create", name="HTTP", map="mp_gov", region="eu", capacity=2, port=27015, compat=COMPAT, phase="waiting")
                ticket = guest.request("/v1/quickplay", region="eu", compat=COMPAT)
                args = dict(lobby=lobby["lobby"]["id"], ticket=ticket["ticket"], endpoint="127.0.0.1:29015", machine=1)
                challenge = host.request("/v1/admission/challenge", **args)
                admitted = host.request("/v1/admission/redeem", **args, challenge=challenge["challenge"], proof=Client.proof(ticket["proof_key"], challenge["payload"]))
                self.assertTrue(admitted["admitted"])
            finally:
                server.shutdown()
                worker.join(timeout=3)
        with self.assertRaises(ValueError):
            Client("http://example.com")

    def test_native_client_loopback(self):
        executable = Path(__file__).resolve().parents[2] / "build" / "coop_master_tests.exe"
        if not executable.exists():
            self.skipTest("build native client tests with scripts/build_master_tests.cmd")
        with Server(("127.0.0.1", 0)) as server:
            worker = threading.Thread(target=server.serve_forever, daemon=True)
            worker.start()
            try:
                result = subprocess.run([str(executable), f"http://127.0.0.1:{server.server_port}"], capture_output=True, text=True, timeout=25)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn("native WinHTTP", result.stdout)
            finally:
                server.shutdown()
                worker.join(timeout=3)


if __name__ == "__main__":
    unittest.main()
