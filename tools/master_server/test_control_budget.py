"""Eight clients sharing one observed IP follow the native control cadence."""
from pathlib import Path
import sys
import threading
import unittest

from client import Client
from relay_control import RelayControl
from server import Directory, Rejected, Server

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from transport_relay.control import bootstrap_proof, parse_bootstrap
from transport_relay.protocol import Frame, Kind, RELAY
from transport_relay.relay import Directory as RelayDirectory


class ControlBudgetTests(unittest.TestCase):
    def test_eight_same_ip_clients_wait_then_run_two_round_loading_cycles(self):
        now = [100.0]
        registry = RelayDirectory(lambda: now[0])
        control = RelayControl(registry, ("127.0.0.1", 41000), enabled=True)
        directory = Directory(lambda: now[0], control)
        compat = dict(protocol="budget", build="test", content="pool", rules="private")
        with Server(("127.0.0.1", 0), directory) as http:
            thread = threading.Thread(target=http.serve_forever, daemon=True)
            thread.start()
            try:
                clients = [Client(f"http://127.0.0.1:{http.server_port}") for _ in range(8)]
                for client in clients:
                    client.connect()
                host = clients[0]
                created = host.request("/v1/lobbies/create", name="Same NAT", map="mp_gov", region="eu", capacity=8,
                                       port=27015, compat=compat, phase="waiting", private=True, relay_required=True)
                lid, code = created["lobby"]["id"], created["join_code"]
                reservations, admitted = [], []
                for machine, guest in enumerate(clients[1:], 1):
                    reserved = guest.request("/v1/admission/reserve", join_code=code, compat=compat)
                    rid = reserved["reservation"]
                    reservations.append(rid)
                    own = guest.request("/v1/relay/bootstrap", lobby=lid, reservation=rid)
                    hosting = host.request("/v1/relay/bootstrap", lobby=lid, reservation=rid)
                    for peer, response in enumerate((hosting, own)):
                        grant = parse_bootstrap(response, lid, rid, peer).credential
                        endpoint = ("127.0.0.1", 33000 + machine * 2 + peer)
                        hello = Frame(Kind.HELLO, 0, peer, RELAY, grant.room, 1, payload=bytes(48)).encode(grant.secret, b"up")
                        challenge = Frame.verify(registry.receive(hello, endpoint)[0][0], grant.secret, b"down")
                        proof = Frame(Kind.PROVE, 0, peer, RELAY, grant.room, 2, payload=challenge.payload).encode(grant.secret, b"up")
                        self.assertTrue(registry.receive(proof, endpoint))
                    args = dict(lobby=lid, ticket=reserved["ticket"], endpoint=own["route"]["endpoint"], machine=machine,
                                relay_room=own["room"], relay_peer=1)
                    challenge = host.request("/v1/admission/challenge", **args)
                    proof = bootstrap_proof(reserved["proof_key"], challenge["payload"], lid, rid, own["room"], challenge["challenge"], machine)
                    accepted = host.request("/v1/admission/redeem", **args, challenge=challenge["challenge"], proof=proof)
                    admitted.append(accepted["client_id"])
                peak = 0
                for second in range(1, 49):
                    now[0] += 1
                    if second % 10 == 0:
                        host.request("/v1/lobbies/heartbeat", lobby=lid, phase="waiting")
                    if second % 3 == 0:
                        host.request("/v1/relay/bootstrap-list", lobby=lid)
                    if second % 8 == 0:
                        for rid, guest in zip(reservations, clients[1:]):
                            for participant in (host, guest):
                                participant.request("/v1/relay/bootstrap", lobby=lid, reservation=rid)
                    peak = max(peak, len(directory.requests["127.0.0.1"]))
                self.assertGreater(peak, 120, "The old per-IP budget must be exercised")
                epoch = "0123456789abcdef"
                host.request("/v1/relay/provision", lobby=lid, match_id=epoch, members=admitted)
                for second in range(1, 49):
                    now[0] += 1
                    if second % 8 == 0:
                        phase = "loading" if second in (8, 24) else "results" if second >= 40 else "playing"
                        host.request("/v1/lobbies/heartbeat", lobby=lid, phase=phase)
                        for participant in clients:
                            credential = participant.request("/v1/relay/credential", lobby=lid, match_id=epoch)
                            self.assertEqual(credential["channels"], [2, 3] if phase == "results" else [1, 2, 3])
                host.request("/v1/lobbies/close", lobby=lid)
                self.assertFalse(registry.rooms)
                self.assertLess(peak, directory.IP_REQUESTS_PER_MINUTE)
            finally:
                http.shutdown()
                thread.join(timeout=3)

    def test_individual_session_still_has_original_limit(self):
        directory = Directory()
        token = directory.dispatch("/v1/session", {})["token"]
        args = {"compat": dict(protocol="p", build="b", content="c", rules="r")}
        for _ in range(directory.SESSION_REQUESTS_PER_MINUTE):
            directory.dispatch("/v1/lobbies/list", args, token)
        with self.assertRaises(Rejected) as context:
            directory.dispatch("/v1/lobbies/list", args, token)
        self.assertEqual(context.exception.status, 429)


if __name__ == "__main__":
    unittest.main()
