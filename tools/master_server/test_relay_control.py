import copy
import concurrent.futures
import io
import json
import queue
from pathlib import Path
import sys
import subprocess
import threading
import time
import unittest
from unittest import mock

from client import Client
from relay_control import RelayControl
from server import Directory, Handler, Rejected, Server

# Only this isolated harness imports the sibling prototype package.
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from transport_relay.client import Peer
from transport_relay.control import parse_response
from transport_relay.protocol import Frame, Invalid, Kind, Policy, RELAY
from transport_relay.relay import Directory as RelayDirectory, Server as RelayServer


COMPAT = {"protocol": "control-test", "build": "test", "content": "pool", "rules": "casual"}
EPOCH = "0123456789abcdef"


class ControlTests(unittest.TestCase):
    def setUp(self):
        self.now = 100.0
        self.relay = RelayDirectory(lambda: self.now)
        self.control = RelayControl(self.relay, ("127.0.0.1", 41000), enabled=True)
        self.master = Directory(lambda: self.now, self.control)
        self.host, self.guest, self.other, self.outsider = [self.new_session() for _ in range(4)]
        self.lobby = self.create(self.host)
        self.first = self.admit(self.guest, 2)
        self.second = self.admit(self.other, 5)

    def call(self, route, data, token=None):
        return self.master.dispatch("/v1/" + route, data, self.host if token is None else token)

    def new_session(self):
        return self.master.dispatch("/v1/session", {})["token"]

    def create(self, host):
        return self.call("lobbies/create", dict(name="Relay", map="mp_gov", region="eu", capacity=8,
                        port=27015, compat=COMPAT, phase="waiting"), host)["lobby"]["id"]

    def admit(self, token, machine, lobby=None, host=None, seats=1):
        lid, owner = lobby or self.lobby, host or self.host
        reserved = self.call("admission/reserve", dict(lobby=lid, compat=COMPAT, seats=seats), token)
        args = dict(lobby=lid, ticket=reserved["ticket"], endpoint=f"127.0.0.1:{29015 + machine}", machine=machine)
        challenge = self.call("admission/challenge", args, owner)
        accepted = self.call("admission/redeem", args | dict(challenge=challenge["challenge"],
                             proof=Client.proof(reserved["proof_key"], challenge["payload"])), owner)
        return reserved | accepted

    def provision(self, epoch=EPOCH, **extra):
        return self.call("relay/provision", dict(lobby=self.lobby, match_id=epoch,
                        members=[self.first["client_id"], self.second["client_id"]]) | extra)

    def reject(self, status, function):
        with self.assertRaises(Rejected) as context:
            function()
        self.assertEqual(context.exception.status, status)

    def credential(self, token, epoch=EPOCH):
        return self.call("relay/credential", dict(lobby=self.lobby, match_id=epoch), token)

    def test_disabled_default_authentication_and_exact_roster(self):
        disabled = Directory()
        token = disabled.dispatch("/v1/session", {})["token"]
        self.reject(404, lambda: disabled.dispatch("/v1/relay/provision", {"lobby": "missing"}, token))
        self.assertFalse(RelayControl(RelayDirectory(), ("127.0.0.1", 41000)).enabled)
        self.reject(401, lambda: self.call("relay/provision", {}, "invalid"))
        self.reject(403, lambda: self.call("relay/provision", {"lobby": self.lobby}, self.guest))
        self.reject(409, lambda: self.provision(members=[self.first["client_id"]]))
        self.reject(400, lambda: self.provision(members=[self.first["client_id"]] * 2))
        self.reject(400, lambda: self.provision(epoch="0" * 16))
        self.assertFalse(self.relay.rooms)

    def test_own_credentials_frozen_machines_and_idempotent_provision(self):
        hosted = self.provision()
        first, second = self.credential(self.guest), self.credential(self.other)
        self.assertEqual(hosted["roster"], [{"peer": 0, "machine": 0}, {"peer": 1, "machine": 2}, {"peer": 2, "machine": 5}])
        self.assertEqual(len({result["secret"] for result in (hosted, first, second)}), 3)
        self.assertEqual({result["room"] for result in (hosted, first, second)}, {hosted["room"]})
        self.assertEqual(parse_response(first, self.lobby, EPOCH, 2).credential.peer, 1)
        self.assertEqual(self.provision(), hosted)
        self.assertEqual(len(self.relay.rooms), 1)
        self.assertEqual(self.master.lobbies[self.lobby]["phase"], "loading")
        self.reject(403, lambda: self.credential(self.outsider))
        self.reject(403, lambda: self.call("relay/credential", dict(lobby=self.lobby, match_id=EPOCH,
                    client_id=self.first["client_id"]), self.outsider))
        self.reject(409, lambda: self.provision(epoch="123456789abcdef0"))
        self.reject(409, lambda: self.call("admission/reserve", dict(lobby=self.lobby, compat=COMPAT), self.outsider))
        listing = json.dumps(self.call("lobbies/list", {"compat": COMPAT}, self.outsider))
        self.assertNotIn(hosted["secret"], listing)
        self.assertNotIn(hosted["room"], listing)

    def test_lifecycle_channel_grants_and_no_result_restart(self):
        hosted = self.provision()
        room = bytes.fromhex(hosted["room"])
        self.call("lobbies/heartbeat", dict(lobby=self.lobby, phase="playing"))
        self.assertEqual(self.credential(self.guest)["channels"], [1, 2, 3])
        self.call("lobbies/heartbeat", dict(lobby=self.lobby, phase="loading"))
        self.call("lobbies/heartbeat", dict(lobby=self.lobby, phase="results"))
        self.assertEqual(self.credential(self.guest)["channels"], [2, 3])
        self.assertEqual(self.relay.credential(room, 1).channels, (2, 3))
        self.assertEqual(self.provision()["channels"], [2, 3])
        self.reject(409, lambda: self.call("lobbies/heartbeat", dict(lobby=self.lobby, phase="playing")))
        self.call("lobbies/heartbeat", dict(lobby=self.lobby, phase="waiting"))
        self.assertNotIn(room, self.relay.rooms)
        self.reject(409, lambda: self.provision())
        fresh = self.provision(epoch="123456789abcdef0")
        self.assertNotEqual(fresh["room"], hosted["room"])
        self.reject(409, lambda: self.call("relay/close", dict(lobby=self.lobby, match_id=EPOCH)))

    def test_departure_revokes_entire_frozen_session(self):
        hosted = self.provision()
        heartbeat = self.call("lobbies/heartbeat", dict(lobby=self.lobby, departed=[self.first["client_id"]]))
        self.assertFalse(heartbeat["relay_status"]["allocated"])
        self.assertNotIn(bytes.fromhex(hosted["room"]), self.relay.rooms)
        self.reject(409, lambda: self.credential(self.other))
        self.assertEqual(self.control.allocations[self.lobby].reason, "frozen allocation no longer valid")

    def test_abort_generation_does_not_revoke_new_match(self):
        old = self.provision()
        self.call("admission/abort", dict(lobby=self.lobby, ticket=self.first["ticket"]))
        self.assertNotIn(bytes.fromhex(old["room"]), self.relay.rooms)
        self.call("lobbies/heartbeat", dict(lobby=self.lobby, phase="waiting"))
        previous = self.first
        self.first = self.admit(self.guest, 2)
        fresh = self.provision(epoch="123456789abcdef0")
        self.call("admission/abort", dict(lobby=self.lobby, ticket=previous["ticket"]))
        self.assertIn(bytes.fromhex(fresh["room"]), self.relay.rooms)
        self.assertEqual(self.credential(self.guest, "123456789abcdef0")["room"], fresh["room"])

    def test_lease_only_host_heartbeat_and_independent_udp_expiry(self):
        hosted = self.provision()
        room = bytes.fromhex(hosted["room"])
        self.now += 20
        self.assertEqual(self.credential(self.guest)["expires_in"], 25)
        self.assertEqual(self.relay.remaining(room), 25)
        self.reject(403, lambda: self.call("lobbies/heartbeat", {"lobby": self.lobby}, self.guest))
        self.call("lobbies/heartbeat", {"lobby": self.lobby})
        self.assertEqual(self.relay.remaining(room), 45)
        self.now += 46
        self.relay.expire(self.now)
        self.assertNotIn(room, self.relay.rooms)
        self.reject(404, lambda: self.credential(self.guest))
        self.assertNotIn(self.lobby, self.control.allocations)

    def test_expired_member_session_and_host_close(self):
        hosted = self.provision()
        self.master.sessions[self.guest]["expires"] = self.now + 1
        self.now += 2
        self.reject(409, lambda: self.call("lobbies/heartbeat", {"lobby": self.lobby}))
        self.assertNotIn(bytes.fromhex(hosted["room"]), self.relay.rooms)
        self.call("lobbies/close", {"lobby": self.lobby})
        self.assertNotIn(self.lobby, self.control.allocations)

    def test_explicit_close_is_host_only_and_idempotent(self):
        hosted = self.provision()
        args = dict(lobby=self.lobby, match_id=EPOCH)
        self.reject(403, lambda: self.call("relay/close", args, self.guest))
        for _ in range(2):
            self.assertEqual(self.call("relay/close", args), {"closed": True})
        self.assertNotIn(bytes.fromhex(hosted["room"]), self.relay.rooms)
        self.reject(409, lambda: self.credential(self.host))

    def test_capacity_limit_and_epoch_limit_fail_without_partial_changes(self):
        self.relay.MAX_ROOMS = 0
        self.reject(503, self.provision)
        self.assertEqual(self.master.lobbies[self.lobby]["phase"], "waiting")
        self.assertFalse(self.master.lobbies[self.lobby]["relay_epochs"])
        self.relay.MAX_ROOMS = 128
        self.control.MAX_EPOCHS = 1
        self.provision()
        self.call("lobbies/heartbeat", dict(lobby=self.lobby, phase="waiting"))
        self.reject(409, lambda: self.provision(epoch="123456789abcdef0"))

    def test_partial_grant_failure_releases_entire_allocation(self):
        authorize = self.relay.authorize
        calls = []
        def partial(room, peer, channels):
            calls.append(peer)
            if len(calls) == 2:
                raise ValueError("simulated grant failure")
            return authorize(room, peer, channels)
        with mock.patch.object(self.relay, "authorize", partial):
            self.reject(503, self.provision)
        self.assertFalse(self.relay.rooms)
        self.assertNotIn(self.lobby, self.control.allocations)
        self.assertEqual(self.master.lobbies[self.lobby]["phase"], "waiting")

    def test_freeze_is_atomic_against_a_final_admission(self):
        reserved = self.call("admission/reserve", dict(lobby=self.lobby, compat=COMPAT), self.outsider)
        args = dict(lobby=self.lobby, ticket=reserved["ticket"], endpoint="127.0.0.1:29021", machine=6)
        challenge = self.call("admission/challenge", args)
        args.update(challenge=challenge["challenge"], proof=Client.proof(reserved["proof_key"], challenge["payload"]))
        barrier = threading.Barrier(2, timeout=2)
        def execute(function):
            barrier.wait()
            try:
                function()
                return 200
            except Rejected as error:
                return error.status
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
            freeze = pool.submit(execute, self.provision)
            admit = pool.submit(execute, lambda: self.call("admission/redeem", args))
            results = (freeze.result(timeout=3), admit.result(timeout=3))
        self.assertEqual(set(results), {200, 409})
        if results[0] == 200:
            self.assertEqual(len(self.control.allocations[self.lobby].members), 3)
            self.assertEqual(self.master.lobbies[self.lobby]["players"], 3)
        else:
            self.assertFalse(self.relay.rooms)
            self.assertEqual(self.master.lobbies[self.lobby]["players"], 4)

    def test_duplicate_machine_and_party_reservations_cannot_freeze(self):
        self.reject(409, lambda: self.admit(self.outsider, 2))
        self.master.lobbies[self.lobby]["members"][self.first["client_id"]] = 2
        self.reject(409, self.provision)
        self.assertFalse(self.relay.rooms)

    def test_response_parser_rejects_cross_match_channel_and_roster_tampering(self):
        result = self.provision()
        for change in ({"room": "X" * 32}, {"match_id": "123456789abcdef0"}, {"lobby": "elsewhere"},
                       {"channels": [1, 2]}, {"peer": True}, {"expires_in": 900}, {"secret": "_" * 43},
                       {"members": [0, 0, 1]}, {"endpoint": {"ip": "224.0.0.1", "port": 41000}}):
            with self.assertRaises(Invalid):
                parse_response(result | change, self.lobby, EPOCH, 0)
        copied = copy.deepcopy(result)
        copied["roster"][1]["machine"] = 0
        with self.assertRaises(Invalid):
            parse_response(copied, self.lobby, EPOCH, 0)
        with self.assertRaises(Invalid):
            parse_response(result, self.lobby, EPOCH, 5)

    def test_remote_plain_http_rejected_even_with_forwarded_proto(self):
        for route in ("session", "admission/reserve", "admission/redeem", "lobbies/create", "lobbies/heartbeat", "relay/credential"):
            with self.subTest(route=route):
                handler = object.__new__(Handler)
                handler.path, handler.client_address, handler.connection = "/v1/" + route, ("198.51.100.1", 1), object()
                handler.headers = {"X-Forwarded-Proto": "https"}
                handler.wfile = io.BytesIO()
                status = []
                handler.send_response = status.append
                handler.send_header = lambda *args: None
                handler.end_headers = lambda: None
                handler.do_POST()
                self.assertEqual(status, [403])
                self.assertIn(b"require TLS", handler.wfile.getvalue())


class CombinedLoopbackTests(unittest.TestCase):
    def test_isolated_cli_starts_on_loopback_and_stops(self):
        script = str(Path(__file__).with_name("server.py"))
        process = subprocess.Popen([sys.executable, "-I", "-u", script, "--bind", "127.0.0.1", "--port", "0"],
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        lines = queue.Queue()
        reader = threading.Thread(target=lambda: lines.put(process.stdout.readline()), daemon=True)
        reader.start()
        try:
            line = lines.get(timeout=3)
            self.assertTrue(line.startswith("United directory listening on 127.0.0.1:"))
            port = int(line.rsplit(":", 1)[1])
            client = Client(f"http://127.0.0.1:{port}").connect()
            self.assertTrue(client.token)
        finally:
            if process.poll() is None:
                process.terminate()
            process.wait(timeout=3)
            reader.join(timeout=1)
            process.stdout.close()
            process.stderr.close()

    def test_authenticated_http_admission_to_three_udp_peers_and_close(self):
        relay = RelayDirectory()
        peers = []
        with RelayServer(directory=relay) as udp:
            control = RelayControl(relay, udp.address, enabled=True)
            directory = Directory(relay_control=control)
            with Server(("127.0.0.1", 0), directory) as http:
                worker = threading.Thread(target=http.serve_forever, daemon=True)
                worker.start()
                try:
                    clients = [Client(f"http://127.0.0.1:{http.server_port}").connect() for _ in range(3)]
                    host = clients[0]
                    lobby = host.request("/v1/lobbies/create", name="Combined", map="mp_gov", region="eu", capacity=3,
                                         port=27015, compat=COMPAT, phase="waiting")["lobby"]["id"]
                    members = []
                    for machine, guest in enumerate(clients[1:], 1):
                        ticket = guest.request("/v1/admission/reserve", lobby=lobby, compat=COMPAT)
                        args = dict(lobby=lobby, ticket=ticket["ticket"], endpoint=f"127.0.0.1:{29015 + machine}", machine=machine)
                        challenge = host.request("/v1/admission/challenge", **args)
                        admitted = host.request("/v1/admission/redeem", **args, challenge=challenge["challenge"],
                                                proof=Client.proof(ticket["proof_key"], challenge["payload"]))
                        members.append(admitted["client_id"])
                    host.request("/v1/relay/provision", lobby=lobby, match_id=EPOCH, members=members)
                    for machine, client in enumerate(clients):
                        response = client.request("/v1/relay/credential", lobby=lobby, match_id=EPOCH)
                        allocation = parse_response(response, lobby, EPOCH, machine)
                        peers.append(Peer(allocation.credential, allocation.endpoint, policy=Policy.RELAY))
                    def pump(predicate):
                        until = time.monotonic() + 3
                        while time.monotonic() < until:
                            for peer in peers:
                                peer.step()
                            if predicate():
                                return
                            time.sleep(0.001)
                        self.fail("combined loopback did not converge")
                    pump(lambda: all(peer.bound for peer in peers))
                    for source, peer in enumerate(peers):
                        for target in range(3):
                            if source != target:
                                for channel in (1, 2, 3):
                                    self.assertTrue(peer.send(target, channel, bytes([source, target, channel]) * 500))
                    pump(lambda: sum(len(peer.received) for peer in peers) == 18)
                    for target, peer in enumerate(peers):
                        self.assertEqual(len(peer.received), 6)
                        for source, channel, payload in peer.received:
                            self.assertEqual(payload, bytes([source, target, channel]) * 500)
                    host.request("/v1/lobbies/heartbeat", lobby=lobby, phase="results")
                    for machine, client in enumerate(clients):
                        changed = parse_response(client.request("/v1/relay/credential", lobby=lobby, match_id=EPOCH), lobby, EPOCH, machine)
                        peers[machine].update_credential(changed.credential)
                        self.assertFalse(peers[machine].send((machine + 1) % 3, 1, b"native denied after result"))
                    host.request("/v1/relay/close", lobby=lobby, match_id=EPOCH)
                    self.assertFalse(relay.rooms)
                finally:
                    for peer in peers:
                        peer.close()
                    http.shutdown()
                    worker.join(timeout=3)


if __name__ == "__main__":
    unittest.main()
