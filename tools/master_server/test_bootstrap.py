import base64
import json
from pathlib import Path
import struct
import sys
import threading
import time
import unittest
from unittest.mock import patch

from client import Client
from relay_control import RelayControl
from server import Directory, Rejected, Server

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from transport_relay.client import Peer
from transport_relay.control import bootstrap_proof, parse_bootstrap, parse_response
from transport_relay.protocol import Frame, Invalid, Kind, Policy, RELAY
from transport_relay.relay import Directory as RelayDirectory, Server as RelayServer


COMPAT = {"protocol": "bootstrap-test", "build": "test", "content": "pool", "rules": "private"}
EPOCH = "0123456789abcdef"
U2MA = struct.Struct("<IBBH")


def admission_wire(kind, value):
    body = json.dumps(value, separators=(",", ":")).encode("ascii")
    if len(body) > 1000:
        raise ValueError("native admission payload limit exceeded")
    return U2MA.pack(0x414D3255, 1, kind, len(body)) + body


def admission_value(wire, expected_kind):
    magic, version, kind, size = U2MA.unpack_from(wire)
    if (magic, version, kind) != (0x414D3255, 1, expected_kind) or size > 1000 or len(wire) != size + 8:
        raise ValueError("invalid native admission envelope")
    return json.loads(wire[8:])


class BootstrapTests(unittest.TestCase):
    def setUp(self):
        self.now = 100.0
        self.relay = RelayDirectory(lambda: self.now)
        self.control = RelayControl(self.relay, ("127.0.0.1", 41000), enabled=True)
        self.master = Directory(lambda: self.now, self.control)
        self.host, self.guest, self.outsider = [self.master.dispatch("/v1/session", {})["token"] for _ in range(3)]
        self.lobby = self.call("lobbies/create", dict(name="Bootstrap", map="mp_gov", region="eu", capacity=4,
                        port=27015, compat=COMPAT, phase="waiting"))["lobby"]["id"]
        self.reserved = self.call("admission/reserve", dict(lobby=self.lobby, compat=COMPAT), self.guest)

    def call(self, route, data, token=None):
        return self.master.dispatch("/v1/" + route, data, self.host if token is None else token)

    def reject(self, status, function):
        with self.assertRaises(Rejected) as context:
            function()
        self.assertEqual(context.exception.status, status)

    def bootstrap(self, token=None):
        return self.call("relay/bootstrap", dict(lobby=self.lobby, reservation=self.reserved["reservation"]), self.guest if token is None else token)

    def bind(self):
        self.join = self.bootstrap()
        self.hosting = self.bootstrap(self.host)
        room = bytes.fromhex(self.join["room"])
        for peer, response in enumerate((self.hosting, self.join)):
            credential = parse_bootstrap(response, self.lobby, self.reserved["reservation"], peer).credential
            endpoint = ("127.0.0.1", 33000 + peer)
            hello = Frame(Kind.HELLO, 0, peer, RELAY, room, 1, payload=bytes(48)).encode(credential.secret, b"up")
            challenge = Frame.verify(self.relay.receive(hello, endpoint)[0][0], credential.secret, b"down")
            proof = Frame(Kind.PROVE, 0, peer, RELAY, room, 2, payload=challenge.payload).encode(credential.secret, b"up")
            self.assertEqual(len(self.relay.receive(proof, endpoint)), 1)
        return dict(lobby=self.lobby, ticket=self.reserved["ticket"], endpoint=self.join["route"]["endpoint"],
                    machine=1, relay_room=self.join["room"], relay_peer=1)

    def admit(self):
        args = self.bind()
        challenge = self.call("admission/challenge", args)
        proof = bootstrap_proof(self.reserved["proof_key"], challenge["payload"], self.lobby, self.reserved["reservation"],
                                self.join["room"], challenge["challenge"], 1)
        args.update(challenge=challenge["challenge"], proof=proof)
        return args, self.call("admission/redeem", args)

    def test_only_own_secrets_idempotency_host_discovery_and_lobby_only(self):
        guest, host = self.bootstrap(), self.bootstrap(self.host)
        self.assertNotEqual(guest["secret"], host["secret"])
        self.assertEqual((guest["peer"], host["peer"], guest["channels"]), (1, 0, [3]))
        self.assertEqual(self.bootstrap(), guest)
        self.assertEqual(len(self.relay.rooms), 1)
        self.reject(403, lambda: self.bootstrap(self.outsider))
        self.reject(403, lambda: self.call("relay/bootstrap-list", {"lobby": self.lobby}, self.guest))
        listing = self.call("relay/bootstrap-list", {"lobby": self.lobby})
        self.assertEqual(len(listing["bootstraps"]), 1)
        self.assertNotIn("secret", json.dumps(listing))
        self.assertEqual(listing["bootstraps"][0]["reservation"], self.reserved["reservation"])
        self.assertEqual(self.master.lobbies[self.lobby]["players"], 1)

    def test_bound_route_required_and_no_direct_fallback(self):
        guest = self.bootstrap()
        args = dict(lobby=self.lobby, ticket=self.reserved["ticket"], machine=1, endpoint=guest["route"]["endpoint"],
                    relay_room=guest["room"], relay_peer=1)
        self.reject(409, lambda: self.call("admission/challenge", args))
        args = self.bind()
        for changed in ({"endpoint": "127.0.0.1:29016"}, {"relay_room": "0" * 32}, {"relay_peer": 0}, {"relay_peer": True}):
            self.reject(403, lambda: self.call("admission/challenge", args | changed))
        direct = {key: value for key, value in args.items() if not key.startswith("relay_")}
        self.reject(403, lambda: self.call("admission/challenge", direct))
        self.assertEqual(self.master.lobbies[self.lobby]["players"], 1)

    def test_direct_challenge_cannot_switch_mid_reservation(self):
        args = dict(lobby=self.lobby, ticket=self.reserved["ticket"], machine=1, endpoint="127.0.0.1:29016")
        self.call("admission/challenge", args)
        self.reject(409, self.bootstrap)
        self.assertFalse(self.relay.rooms)

    def test_required_relay_is_published_immutable_and_prevents_direct_admission(self):
        self.call("lobbies/close", {"lobby": self.lobby})
        args = dict(name="Required relay", map="mp_gov", region="eu", capacity=4,
                    port=27015, compat=COMPAT, phase="waiting", relay_required=True)
        self.control.enabled = False
        self.reject(404, lambda: self.call("lobbies/create", args))
        self.control.enabled = True
        created = self.call("lobbies/create", args)
        self.lobby = created["lobby"]["id"]
        self.assertIs(created["lobby"]["relay_required"], True)
        self.assertIs(self.call("lobbies/list", {"compat": COMPAT}, self.guest)["lobbies"][0]["relay_required"], True)
        self.reserved = self.call("quickplay", {"compat": COMPAT, "region": "eu"}, self.guest)
        self.assertIs(self.reserved["lobby"]["relay_required"], True)
        heartbeat = self.call("lobbies/heartbeat", {"lobby": self.lobby, "relay_required": False})
        self.assertIs(heartbeat["lobby"]["relay_required"], True)
        direct = dict(lobby=self.lobby, ticket=self.reserved["ticket"], machine=1, endpoint="127.0.0.1:29016")
        self.reject(403, lambda: self.call("admission/challenge", direct))
        self.reject(403, lambda: self.call("admission/redeem", direct | {"challenge": "forged", "proof": "forged"}))
        self.assertEqual(self.master.lobbies[self.lobby]["players"], 1)
        _, accepted = self.admit()
        self.assertTrue(accepted["admitted"])

    def test_partial_allocation_failure_rolls_back_and_disabled_stays_off(self):
        with patch.object(self.relay, "shorten", side_effect=ValueError("injected lease failure")):
            self.reject(503, self.bootstrap)
        self.assertFalse(self.relay.rooms)
        self.assertFalse(self.control.bootstraps)
        self.assertNotIn("bootstrap_room", self.master.reservations[self.reserved["reservation"]])
        self.control.enabled = False
        self.reject(404, self.bootstrap)
        self.control.enabled = True
        self.assertEqual(self.bootstrap()["stage"], "pending")

    def test_pending_absolute_expiry_cancel_and_host_loss(self):
        response = self.bootstrap()
        self.now += 10.25
        self.call("lobbies/heartbeat", {"lobby": self.lobby})
        self.assertLessEqual(self.bootstrap()["expires_in"], 10)
        self.now += 10
        self.relay.expire(self.now)
        self.assertNotIn(bytes.fromhex(response["room"]), self.relay.rooms)
        self.reject(409, self.bootstrap)
        self.reserved = self.call("admission/reserve", dict(lobby=self.lobby, compat=COMPAT), self.guest)
        self.bootstrap()
        self.call("admission/cancel", {"reservation": self.reserved["reservation"]}, self.guest)
        self.assertFalse(self.relay.rooms)
        self.reserved = self.call("admission/reserve", dict(lobby=self.lobby, compat=COMPAT), self.guest)
        self.bootstrap()
        self.call("lobbies/close", {"lobby": self.lobby})
        self.assertFalse(self.relay.rooms)

    def test_admitted_lobby_survives_waiting_and_cached_redeem_does_not_renew(self):
        args, accepted = self.admit()
        self.assertEqual(self.bootstrap()["stage"], "admitted_lobby")
        self.now += 20
        self.assertEqual(self.call("admission/redeem", args), accepted)
        self.assertEqual(self.bootstrap()["expires_in"], 25)
        self.call("lobbies/heartbeat", {"lobby": self.lobby})
        self.assertEqual(self.bootstrap()["expires_in"], 45)
        self.assertEqual(self.bootstrap()["secret"], self.join["secret"])
        for _ in range(4):
            self.now += 30
            self.call("lobbies/heartbeat", {"lobby": self.lobby})
        self.assertEqual(self.bootstrap()["stage"], "admitted_lobby")
        self.assertEqual(self.bootstrap()["channels"], [3])
        self.now += 46
        self.relay.expire(self.now)
        self.assertFalse(self.relay.rooms)

    def test_late_proof_abort_and_credentials_do_not_cross_reservation_generations(self):
        old_args, _ = self.admit()
        old_reservation, old_room = self.reserved, self.join["room"]
        self.call("admission/abort", dict(lobby=self.lobby, ticket=old_reservation["ticket"]))
        self.assertFalse(self.relay.rooms)
        self.reserved = self.call("admission/reserve", dict(lobby=self.lobby, compat=COMPAT), self.guest)
        fresh = self.bootstrap()
        self.assertNotEqual(old_room, fresh["room"])
        self.reject(409, lambda: self.call("admission/redeem", old_args))
        self.call("admission/abort", dict(lobby=self.lobby, ticket=old_reservation["ticket"]))
        self.assertIn(bytes.fromhex(fresh["room"]), self.relay.rooms)
        self.reject(409, lambda: self.call("relay/bootstrap", dict(lobby=self.lobby, reservation=old_reservation["reservation"]), self.guest))

    def test_redeem_still_requires_secret_proof_and_binds_cached_route(self):
        args = self.bind()
        challenge = self.call("admission/challenge", args)
        self.reject(403, lambda: self.call("admission/redeem", args | dict(challenge=challenge["challenge"], proof="stolen-ticket")))
        self.assertEqual(self.bootstrap()["stage"], "pending")
        args["challenge"] = challenge["challenge"]
        args["proof"] = bootstrap_proof(self.reserved["proof_key"], challenge["payload"], self.lobby,
                                         self.reserved["reservation"], self.join["room"], challenge["challenge"], 1)
        self.call("admission/redeem", args)
        self.reject(403, lambda: self.call("admission/redeem", args | {"relay_room": "0" * 32}))
        self.reject(403, lambda: self.call("admission/redeem", args | {"relay_peer": True}))
        self.assertEqual(self.master.lobbies[self.lobby]["players"], 2)

    def test_client_schema_and_signed_claim_route_validation(self):
        args = self.bind()
        for change in ({"peer": 0}, {"channels": [1, 2, 3]}, {"expires_in": 21}, {"reservation": "other"}, {"remote_peer": True}):
            with self.assertRaises(Invalid):
                parse_bootstrap(self.join | change, self.lobby, self.reserved["reservation"], 1)
        challenge = self.call("admission/challenge", args)
        with self.assertRaises(Invalid):
            bootstrap_proof(self.reserved["proof_key"], challenge["payload"], self.lobby, self.reserved["reservation"],
                            "0" * 32, challenge["challenge"], 1)
        claims = json.loads(base64.urlsafe_b64decode(challenge["payload"] + "=" * (-len(challenge["payload"]) % 4)))
        self.assertEqual(claims["relay_room"], self.join["room"])
        self.assertEqual(claims["relay_peer"], 1)


class RealBootstrapTests(unittest.TestCase):
    def test_http_and_relay_only_native_admission_then_explicit_match_migration(self):
        now = [100.0]
        registry = RelayDirectory(lambda: now[0])
        peers = []
        with RelayServer(directory=registry) as udp:
            control = RelayControl(registry, udp.address, enabled=True)
            directory = Directory(lambda: now[0], control)
            with Server(("127.0.0.1", 0), directory) as http:
                thread = threading.Thread(target=http.serve_forever, daemon=True)
                thread.start()
                try:
                    host, guest = [Client(f"http://127.0.0.1:{http.server_port}").connect() for _ in range(2)]
                    lobby = host.request("/v1/lobbies/create", name="Relay-only admission", map="mp_gov", region="eu", capacity=2,
                                         port=27015, compat=COMPAT, phase="waiting", relay_required=True)["lobby"]["id"]
                    ticket = guest.request("/v1/admission/reserve", lobby=lobby, compat=COMPAT)
                    guest_response = guest.request("/v1/relay/bootstrap", lobby=lobby, reservation=ticket["reservation"])
                    listing = host.request("/v1/relay/bootstrap-list", lobby=lobby)
                    self.assertEqual(listing["bootstraps"][0]["reservation"], ticket["reservation"])
                    host_response = host.request("/v1/relay/bootstrap", lobby=lobby, reservation=ticket["reservation"])
                    for peer, response in enumerate((host_response, guest_response)):
                        data = parse_bootstrap(response, lobby, ticket["reservation"], peer)
                        peers.append(Peer(data.credential, data.endpoint, policy=Policy.RELAY, clock=lambda: now[0]))
                    def pump(predicate):
                        deadline = time.monotonic() + 3
                        while time.monotonic() < deadline:
                            for peer in peers:
                                peer.step()
                            if predicate():
                                return
                            time.sleep(0.001)
                        self.fail("relay-only admission did not converge")
                    pump(lambda: all(peer.bound for peer in peers))
                    self.assertTrue(all(peer.relay == udp.address for peer in peers))
                    packet = admission_wire(1, dict(lobby=lobby, reservation=ticket["reservation"], ticket=ticket["ticket"]))
                    self.assertTrue(peers[1].send(0, 3, packet))
                    pump(lambda: bool(peers[0].received))
                    source, channel, packet = peers[0].received.popleft()
                    self.assertEqual((source, channel), (1, 3))
                    ticket_wire = admission_value(packet, 1)
                    self.assertEqual(ticket_wire["reservation"], ticket["reservation"])
                    args = dict(lobby=lobby, ticket=ticket_wire["ticket"], endpoint=guest_response["route"]["endpoint"],
                                machine=1, relay_room=guest_response["room"], relay_peer=1)
                    challenge = host.request("/v1/admission/challenge", **args)
                    payload = dict(lobby=lobby, reservation=ticket["reservation"], challenge=challenge["challenge"], payload=challenge["payload"],
                                   endpoint=args["endpoint"], machine=1, relay_room=args["relay_room"], relay_peer=1)
                    challenge_wire = admission_wire(2, payload)
                    self.assertLessEqual(len(challenge_wire), 1008)
                    self.assertTrue(peers[0].send(1, 3, challenge_wire))
                    pump(lambda: bool(peers[1].received))
                    source, channel, packet = peers[1].received.popleft()
                    self.assertEqual((source, channel), (0, 3))
                    received = admission_value(packet, 2)
                    proof = bootstrap_proof(ticket["proof_key"], received["payload"], lobby, ticket["reservation"],
                                            guest_response["room"], received["challenge"], 1)
                    proof_wire = admission_wire(3, dict(lobby=lobby, reservation=ticket["reservation"], challenge=received["challenge"],
                                                       proof=proof, relay_room=args["relay_room"], relay_peer=1))
                    self.assertTrue(peers[1].send(0, 3, proof_wire))
                    pump(lambda: bool(peers[0].received))
                    source, channel, packet = peers[0].received.popleft()
                    self.assertEqual((source, channel), (1, 3))
                    received = admission_value(packet, 3)
                    args.update(challenge=received["challenge"], proof=received["proof"])
                    accepted = host.request("/v1/admission/redeem", **args)
                    self.assertTrue(accepted["admitted"])
                    self.assertEqual(guest.request("/v1/relay/bootstrap", lobby=lobby, reservation=ticket["reservation"])["stage"], "admitted_lobby")
                    self.assertFalse(peers[1].send(0, 1, b"native traffic before migration"))
                    now[0] += 11
                    host.request("/v1/lobbies/heartbeat", lobby=lobby)
                    self.assertTrue(peers[0].send(1, 3, b"lobby still open after eleven seconds"))
                    pump(lambda: bool(peers[1].received))
                    self.assertEqual(peers[1].received.popleft()[2], b"lobby still open after eleven seconds")
                    frozen = host.request("/v1/relay/provision", lobby=lobby, match_id=EPOCH, members=[accepted["client_id"]])
                    close_args = dict(lobby=lobby, reservation=ticket["reservation"], room=guest_response["room"], match_id=EPOCH)
                    from urllib.error import HTTPError
                    with self.assertRaises(HTTPError) as error:
                        host.request("/v1/relay/bootstrap-close", **close_args)
                    self.assertEqual(error.exception.code, 409)
                    for machine, client in enumerate((host, guest)):
                        response = client.request("/v1/relay/credential", lobby=lobby, match_id=EPOCH)
                        allocation = parse_response(response, lobby, EPOCH, machine)
                        peers.append(Peer(allocation.credential, allocation.endpoint, policy=Policy.RELAY, clock=lambda: now[0]))
                    pump(lambda: all(peer.bound for peer in peers))
                    for _ in range(2):
                        self.assertTrue(host.request("/v1/relay/bootstrap-close", **close_args)["closed"])
                    self.assertNotIn(bytes.fromhex(guest_response["room"]), registry.rooms)
                    self.assertIn(bytes.fromhex(frozen["room"]), registry.rooms)
                    self.assertEqual(host.request("/v1/admission/redeem", **args), accepted)
                    self.assertEqual(len(registry.rooms), 1)
                    self.assertTrue(peers[3].send(0, 1, b"native channel after frozen migration"))
                    pump(lambda: bool(peers[2].received))
                    self.assertEqual(peers[2].received.popleft()[2], b"native channel after frozen migration")
                finally:
                    for peer in peers:
                        peer.close()
                    http.shutdown()
                    thread.join(timeout=3)


if __name__ == "__main__":
    unittest.main()
