import collections
import secrets
import socket
import time
import unittest
from unittest import mock

from client import LocalAdapter, Peer, udp_socket
from protocol import Channel, Frame, FRAGMENT_BYTES, Invalid, Kind, MAX_DATAGRAM, MAX_WIRE, Policy, RELAY, Reassembly, ReplayWindow, direct_allowed
from relay import Directory, Server


def pump(adapters, predicate, timeout=3):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        for adapter in adapters:
            adapter.step()
        if predicate():
            return
        time.sleep(0.001)
    raise AssertionError("loopback transport did not converge")


class ProtocolTests(unittest.TestCase):
    def test_wire_bounds_authentication_and_bindings(self):
        secret, room = secrets.token_bytes(32), secrets.token_bytes(16)
        frame = Frame(Kind.DATA, Channel.GAME, 0, 1, room, 1, 1, payload=bytes(FRAGMENT_BYTES))
        wire = frame.encode(secret, b"up")
        self.assertEqual(len(wire), MAX_WIRE)
        self.assertLessEqual(len(wire), 1200)
        self.assertEqual(Frame.verify(wire, secret, b"up"), frame)
        for bad in (wire[:-1], wire + b"x", bytes([wire[0] ^ 1]) + wire[1:], wire[:-1] + bytes([wire[-1] ^ 1])):
            with self.assertRaises(Invalid):
                Frame.verify(bad, secret, b"up")
        for direction, key in ((b"down", secret), (b"up", secrets.token_bytes(32))):
            with self.assertRaises(Invalid):
                Frame.verify(wire, key, direction)
        for change in ({"channel": 0}, {"source": 1}, {"count": 9}, {"sequence": 0}, {"payload": bytes(1025)}):
            values = vars(frame) | change
            with self.assertRaises(Invalid):
                Frame(**values).encode(secret, b"up")

    def test_replay_reorder_and_window_limit(self):
        window = ReplayWindow()
        self.assertTrue(window.accept(5))
        self.assertTrue(window.accept(3))
        self.assertFalse(window.accept(3))
        self.assertFalse(window.accept(0))
        self.assertTrue(window.accept(300))
        self.assertFalse(window.accept(5))
        self.assertTrue(window.accept(299))

    def test_fragments_loss_reorder_duplicate_and_no_head_of_line_block(self):
        assembly = Reassembly()
        room = bytes(16)
        def fragment(message, index, payload):
            return Frame(Kind.FORWARD, 1, 0, 1, room, 1 + index, message, index, 3, payload)
        last, first, middle = fragment(1, 2, b"last"), fragment(1, 0, b"a" * 1024), fragment(1, 1, b"b" * 1024)
        self.assertIsNone(assembly.add(last, 0))
        self.assertIsNone(assembly.add(first, 0))
        self.assertIsNone(assembly.add(first, 0))
        self.assertEqual(assembly.add(middle, 0), b"a" * 1024 + b"b" * 1024 + b"last")
        self.assertIsNone(assembly.add(first, 0))
        self.assertIsNone(assembly.add(fragment(2, 0, b"x" * 1024), 0))
        complete = Frame(Kind.FORWARD, 1, 0, 1, room, 10, 3, payload=b"later survives")
        self.assertEqual(assembly.add(complete, 0.1), b"later survives")
        assembly.expire(1.1)
        self.assertEqual(assembly.bytes, 0)
        self.assertIsNone(assembly.add(fragment(2, 1, b"x" * 1024), 1.2))
        self.assertIsNone(assembly.add(fragment(2, 2, b"x"), 1.2))

    def test_reassembly_memory_is_bounded(self):
        assembly = Reassembly()
        for message in range(1, 200):
            for index in (0, 1, 2):
                frame = Frame(Kind.FORWARD, 1, 0, 1, bytes(16), message * 8 + index, message, index, 8, bytes(1024))
                assembly.add(frame, 0)
        self.assertLessEqual(assembly.bytes, assembly.MAX_BYTES)
        self.assertLessEqual(len(assembly.pending), assembly.MAX_PENDING)
        assembly.expire(2)
        self.assertEqual((assembly.bytes, len(assembly.pending)), (0, 0))

    def test_explicit_direct_and_private_policy(self):
        self.assertTrue(direct_allowed("8.8.8.8"))
        for ip in ("192.168.1.4", "172.16.0.4", "10.0.0.4"):
            self.assertFalse(direct_allowed(ip))
            self.assertFalse(direct_allowed(ip, Policy.PRIVATE_LAN))
            self.assertTrue(direct_allowed(ip, Policy.PRIVATE_LAN, same_public_ip=True))
        for ip in ("127.0.0.1", "169.254.1.1", "224.0.0.1", "0.0.0.0", "example.com", "10.00.0.1"):
            self.assertFalse(direct_allowed(ip, Policy.PRIVATE_LAN, same_public_ip=True))
        self.assertFalse(direct_allowed("8.8.8.8", Policy.RELAY))


class RelayTests(unittest.TestCase):
    def setUp(self):
        self.now = 10.0
        self.directory = Directory(lambda: self.now)
        self.room, self.credentials = self.directory.allocate(3, channels=(1, 2, 3))
        self.sequences = [0] * 8
        self.addresses = [("127.0.0.1", 31000 + peer) for peer in range(8)]

    def frame(self, peer, kind, payload=b"", channel=0, target=RELAY, message=0):
        self.sequences[peer] += 1
        return Frame(kind, channel, peer, target, self.room, self.sequences[peer], message, payload=payload).encode(self.credentials[peer].secret, b"up")

    def bind(self, peer, address=None):
        address = address or self.addresses[peer]
        nonce = secrets.token_bytes(16)
        hello = self.frame(peer, Kind.HELLO, nonce + bytes(32))
        replies = self.directory.receive(hello, address)
        self.assertEqual(len(replies), 1)
        challenge = Frame.verify(replies[0][0], self.credentials[peer].secret, b"down")
        self.assertLessEqual(len(replies[0][0]), len(hello))
        proof = self.frame(peer, Kind.PROVE, challenge.payload)
        replies = self.directory.receive(proof, address)
        self.assertEqual(Frame.verify(replies[0][0], self.credentials[peer].secret, b"down").kind, Kind.BOUND)

    def test_all_eight_peers_full_mesh_all_channels(self):
        self.room, self.credentials = self.directory.allocate(8, channels=(1, 2, 3))
        for peer in range(8):
            self.bind(peer)
        for source in range(8):
            for target in range(8):
                if source == target:
                    continue
                for channel in (1, 2, 3):
                    data = bytes([source, target, channel])
                    replies = self.directory.receive(self.frame(source, Kind.DATA, data, channel, target, 1), self.addresses[source])
                    self.assertEqual(replies[0][1], self.addresses[target])
                    result = Frame.verify(replies[0][0], self.credentials[target].secret, b"down")
                    self.assertEqual((result.source, result.target, result.channel, result.payload), (source, target, channel, data))
        self.assertEqual(self.directory.stats["forwarded"], 8 * 7 * 3)

    def test_no_open_relay_wrong_key_peer_room_source_or_replay(self):
        self.bind(0)
        self.bind(1)
        wire = self.frame(0, Kind.DATA, b"one", 1, 1, 1)
        self.assertEqual(len(self.directory.receive(wire, self.addresses[0])), 1)
        self.assertEqual(self.directory.receive(wire, self.addresses[0]), [])
        self.assertEqual(self.directory.receive(self.frame(0, Kind.DATA, b"two", 1, 1, 2), self.addresses[2]), [])
        forged = Frame(Kind.DATA, 1, 1, 0, self.room, 999, 1, payload=b"forged").encode(self.credentials[0].secret, b"up")
        self.assertEqual(self.directory.receive(forged, self.addresses[1]), [])
        other = Frame(Kind.DATA, 1, 0, 1, secrets.token_bytes(16), 999, 1, payload=b"other room").encode(self.credentials[0].secret, b"up")
        self.assertEqual(self.directory.receive(other, self.addresses[0]), [])
        self.assertEqual(self.directory.receive(self.frame(0, Kind.DATA, b"unbound", 2, 2, 3), self.addresses[0]), [])
        self.assertEqual(self.directory.receive(bytes(MAX_WIRE + 1), self.addresses[0]), [])

    def test_endpoint_rebinding_requires_same_source_nonce_proof(self):
        self.bind(0)
        self.bind(1)
        new_address = ("127.0.0.1", 32000)
        hello = self.frame(0, Kind.HELLO, secrets.token_bytes(16) + bytes(32))
        reply = self.directory.receive(hello, new_address)[0][0]
        challenge = Frame.verify(reply, self.credentials[0].secret, b"down")
        self.assertEqual(self.directory.rooms[self.room]["peers"][0].endpoint, self.addresses[0])
        wrong = self.frame(0, Kind.PROVE, challenge.payload)
        self.assertEqual(self.directory.receive(wrong, self.addresses[2]), [])
        # Allow the peer's control token bucket to refill after the deliberate rejection.
        self.now += 1
        correct = self.frame(0, Kind.PROVE, challenge.payload)
        self.assertEqual(len(self.directory.receive(correct, new_address)), 1)
        self.assertEqual(self.directory.rooms[self.room]["peers"][0].endpoint, new_address)
        self.assertEqual(self.directory.receive(self.frame(0, Kind.DATA, b"old", 1, 1, 1), self.addresses[0]), [])
        self.assertEqual(len(self.directory.receive(self.frame(0, Kind.DATA, b"new", 1, 1, 2), new_address)), 1)
        self.assertEqual(self.directory.receive(correct, self.addresses[0]), [])

    def test_room_endpoint_and_challenge_expiry(self):
        self.bind(0)
        self.bind(1)
        self.now += 16
        self.assertEqual(self.directory.receive(self.frame(0, Kind.DATA, b"idle", 1, 1, 1), self.addresses[0]), [])
        hello = self.frame(0, Kind.HELLO, secrets.token_bytes(16) + bytes(32))
        challenge = Frame.verify(self.directory.receive(hello, self.addresses[0])[0][0], self.credentials[0].secret, b"down")
        self.now += 4
        self.assertEqual(self.directory.receive(self.frame(0, Kind.PROVE, challenge.payload), self.addresses[0]), [])
        self.now += 61
        self.directory.expire(self.now)
        self.assertNotIn(self.room, self.directory.rooms)
        with self.assertRaises(Invalid):
            self.directory.renew(self.room)

    def test_bounded_data_control_and_allocation(self):
        for bad in (0, 1, 9, True):
            with self.assertRaises(Invalid):
                self.directory.allocate(bad)
        self.bind(0)
        self.bind(1)
        forwarded = sum(bool(self.directory.receive(self.frame(0, Kind.DATA, bytes(1024), 1, 1, n + 1), self.addresses[0])) for n in range(300))
        self.assertGreater(forwarded, 0)
        self.assertLess(forwarded, 100)
        answered = sum(bool(self.directory.receive(self.frame(0, Kind.HELLO, bytes(48)), self.addresses[0])) for _ in range(100))
        self.assertLessEqual(answered, 2)
        self.assertLessEqual(len(self.directory.rooms[self.room]["peers"]), 8)

    def test_pre_admission_lobby_only_and_revocation(self):
        self.room, self.credentials = self.directory.allocate(3)
        self.assertEqual(self.credentials[0].channels, (3,))
        self.bind(0)
        self.bind(1)
        self.assertEqual(self.directory.receive(self.frame(0, Kind.DATA, b"native denied", 1, 1, 1), self.addresses[0]), [])
        self.assertEqual(len(self.directory.receive(self.frame(0, Kind.DATA, b"lobby allowed", 3, 1, 2), self.addresses[0])), 1)
        self.directory.authorize(self.room, 0, (1, 2, 3))
        self.assertEqual(self.directory.receive(self.frame(0, Kind.DATA, b"recipient not admitted", 1, 1, 3), self.addresses[0]), [])
        self.directory.authorize(self.room, 1, (1, 2, 3))
        self.assertEqual(len(self.directory.receive(self.frame(0, Kind.DATA, b"both admitted", 1, 1, 4), self.addresses[0])), 1)
        self.directory.revoke(self.room, 1)
        self.assertEqual(self.directory.receive(self.frame(0, Kind.DATA, b"recipient left", 1, 1, 5), self.addresses[0]), [])
        self.assertEqual(self.directory.receive(self.frame(1, Kind.HELLO, bytes(48)), self.addresses[1]), [])


class SocketTests(unittest.TestCase):
    def test_actual_udp_loss_reorder_large_and_empty_datagrams(self):
        directory = Directory()
        _, credentials = directory.allocate(2, channels=(1, 2, 3))
        now = [10.0]
        with Server(directory=directory) as server:
            peers = [Peer(credential, server.address, policy=Policy.RELAY, clock=lambda: now[0]) for credential in credentials]
            try:
                pump(peers, lambda: all(peer.bound for peer in peers))
                payload = bytes(range(256)) * 32
                self.assertTrue(peers[0].send(1, 1, payload))
                ordered = list(peers[0].queued)
                peers[0].queued.clear()
                # The relay receives real UDP fragments in reverse order, with one missing.
                for index in reversed(range(len(ordered))):
                    if index != 2:
                        peers[0].emit(ordered[index][1])
                self.assertTrue(peers[0].send(1, 1, b"later datagram"))
                pump(peers, lambda: bool(peers[1].received))
                self.assertEqual(peers[1].received.popleft(), (0, 1, b"later datagram"))
                self.assertFalse(peers[1].received)
                now[0] += 1.1
                peers[1].step()
                self.assertFalse(peers[1].reassembly.pending)
                self.assertTrue(peers[0].send(1, 2, payload))
                frames = list(peers[0].queued)
                peers[0].queued.clear()
                for _, wire in reversed(frames):
                    peers[0].emit(wire)
                pump(peers, lambda: bool(peers[1].received))
                self.assertEqual(peers[1].received.popleft(), (0, 2, payload))
                self.assertTrue(peers[0].send(1, 3, b""))
                pump(peers, lambda: bool(peers[1].received))
                self.assertEqual(peers[1].received.popleft(), (0, 3, b""))
            finally:
                for peer in peers:
                    peer.close()

    def test_three_peers_all_socket_channels_fragmentation_and_rebinding(self):
        directory = Directory()
        room, credentials = directory.allocate(3, channels=(1, 2, 3))
        apps, adapters = [], []
        with Server(directory=directory) as server:
            try:
                for credential in credentials:
                    application = {channel: udp_socket() for channel in (1, 2, 3)}
                    apps.append(application)
                    peer = Peer(credential, server.address, policy=Policy.RELAY)
                    adapters.append(LocalAdapter(peer, {channel: sock.getsockname() for channel, sock in application.items()}))
                pump(adapters, lambda: all(adapter.peer.bound for adapter in adapters))
                expected = {}
                for source in range(3):
                    for target in range(3):
                        if source == target:
                            continue
                        for channel in (1, 2, 3):
                            payload = bytes([source, target, channel]) * 900
                            expected[(source, target, channel)] = payload
                            apps[source][channel].sendto(payload, adapters[source].addresses[(target, channel)])
                got = {}
                def delivered():
                    for target, application in enumerate(apps):
                        for channel, sock in application.items():
                            while True:
                                try:
                                    payload, source_address = sock.recvfrom(MAX_DATAGRAM + 1)
                                except BlockingIOError:
                                    break
                                source = next(peer for (peer, ch), address in adapters[target].addresses.items() if ch == channel and address == source_address)
                                got[(source, target, channel)] = payload
                    return len(got) == len(expected)
                pump(adapters, delivered)
                self.assertEqual(got, expected)
                old = adapters[1].peer.socket.getsockname()
                adapters[1].peer.rebind()
                pump(adapters, lambda: adapters[1].peer.bound)
                self.assertNotEqual(old, adapters[1].peer.socket.getsockname())
                apps[1][1].sendto(b"after rebind", adapters[1].addresses[(2, 1)])
                def rebound():
                    try:
                        payload, address = apps[2][1].recvfrom(100)
                    except BlockingIOError:
                        return False
                    self.assertEqual((payload, address), (b"after rebind", adapters[2].addresses[(1, 1)]))
                    return True
                pump(adapters, rebound)
                self.assertEqual(directory.stats["bound"], 4)
            finally:
                for adapter in adapters:
                    adapter.close()
                for application in apps:
                    for sock in application.values():
                        sock.close()
        self.assertFalse(server.thread.is_alive())
        self.assertEqual(server.socket.fileno(), -1)
        self.assertFalse(directory.rooms)

    def test_client_queue_limits_timeout_and_wrong_server(self):
        directory = Directory()
        _, credentials = directory.allocate(2, channels=(1, 2, 3))
        now = [0.0]
        with Server(directory=directory) as server:
            with self.assertRaises(Invalid):
                Peer(credentials[0], server.address)
            peer = Peer(credentials[0], server.address, policy=Policy.RELAY, clock=lambda: now[0])
            try:
                peer.bound = True
                self.assertFalse(peer.send(1, 1, bytes(MAX_DATAGRAM + 1)))
                self.assertFalse(peer.send(7, 1, b"unallocated"))
                for _ in range(16):
                    self.assertTrue(peer.send(1, 1, bytes(MAX_DATAGRAM)))
                self.assertFalse(peer.send(1, 1, b"full"))
                self.assertEqual(len(peer.queued), peer.MAX_QUEUED)
                now[0] = 1
                peer.step()
                peer.step()
                self.assertEqual(len(peer.queued), 0)
                self.assertEqual(peer.stats["queue_expired"], 128)
                frame = Frame(Kind.FORWARD, 1, 1, 0, credentials[0].room, 1, 1, payload=b"wrong source").encode(credentials[0].secret, b"down")
                peer.receive(frame, ("127.0.0.1", server.address[1] + 1), now[0])
                self.assertFalse(peer.received)
                peer.bound = False
                now[0] = 11
                peer.step()
                self.assertTrue(peer.failed)
            finally:
                peer.close()

    def test_local_adapter_rejects_stranger_and_cleans_partial_start(self):
        directory = Directory()
        _, credentials = directory.allocate(2, channels=(1, 2, 3))
        sockets = []
        with Server(directory=directory) as server:
            apps = {channel: udp_socket() for channel in (1, 2, 3)}
            peer = Peer(credentials[0], server.address, policy=Policy.RELAY)
            adapter = LocalAdapter(peer, {channel: sock.getsockname() for channel, sock in apps.items()})
            stranger = udp_socket()
            try:
                stranger.sendto(b"injected", adapter.addresses[(1, 1)])
                pump([adapter], lambda: adapter.stats["wrong_local_source"] > 0)
                self.assertFalse(peer.queued)
            finally:
                adapter.close()
                stranger.close()
            peer = Peer(credentials[0], server.address, policy=Policy.RELAY)
            def failing_socket():
                if len(sockets) == 2:
                    raise OSError("simulated bind failure")
                sockets.append(udp_socket())
                return sockets[-1]
            try:
                with mock.patch("client.udp_socket", failing_socket):
                    with self.assertRaises(OSError):
                        LocalAdapter(peer, {channel: sock.getsockname() for channel, sock in apps.items()})
                self.assertTrue(peer.closed)
                self.assertTrue(all(sock.fileno() == -1 for sock in sockets))
            finally:
                peer.close()
                for sock in apps.values():
                    sock.close()


if __name__ == "__main__":
    unittest.main()
