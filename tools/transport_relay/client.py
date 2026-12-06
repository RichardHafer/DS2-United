"""Opt-in relay peer and a loopback socket adapter; no game process integration."""
from __future__ import annotations

import collections
import ipaddress
import secrets
import socket
import time

if __package__:
    from .protocol import Bucket, Channel, Credential, Frame, FRAGMENT_BYTES, Invalid, Kind, MAX_DATAGRAM, MAX_WIRE, Policy, RELAY, Reassembly, ReplayWindow
else:
    from protocol import Bucket, Channel, Credential, Frame, FRAGMENT_BYTES, Invalid, Kind, MAX_DATAGRAM, MAX_WIRE, Policy, RELAY, Reassembly, ReplayWindow


def udp_socket():
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        sock.bind(("127.0.0.1", 0))
        sock.setblocking(False)
        return sock
    except BaseException:
        sock.close()
        raise


class Peer:
    MAX_QUEUED, QUEUE_TTL, HANDSHAKE_TTL = 128, 0.25, 10.0

    def __init__(self, credential: Credential, relay, *, policy=Policy.DIRECT_ONLY, clock=time.monotonic, bind_ip="127.0.0.1"):
        if policy != Policy.RELAY:
            raise Invalid("relay requires explicit opt-in")
        if len(credential.room) != 16 or len(credential.secret) != 32 or credential.peer not in credential.members or not 2 <= len(credential.members) <= 8:
            raise Invalid("invalid credential")
        if len(set(credential.members)) != len(credential.members) or any(type(p) is not int or p not in range(8) for p in credential.members):
            raise Invalid("invalid member allocation")
        if not credential.channels or any(c not in (1, 2, 3) for c in credential.channels):
            raise Invalid("invalid channel allocation")
        if not isinstance(relay, tuple) or len(relay) != 2 or not 1 <= relay[1] <= 65535:
            raise Invalid("invalid relay endpoint")
        ipaddress.IPv4Address(relay[0])
        ipaddress.IPv4Address(bind_ip)
        self.credential, self.relay, self.clock, self.bind_ip = credential, relay, clock, bind_ip
        self.socket = self.new_socket()
        self.sequence, self.message = 0, 0
        self.replay, self.reassembly = ReplayWindow(), Reassembly()
        self.queued, self.received = collections.deque(), collections.deque()
        self.stats = collections.Counter()
        self.pacing = Bucket(262144, 65536, clock())
        self.packet_pacing = Bucket(500, 128, clock())
        self.bound, self.failed, self.closed = False, False, False
        self.nonce, self.challenge = secrets.token_bytes(16), b""
        self.started, self.last_remote, self.last_hello, self.last_keepalive = clock(), clock(), -1e20, clock()

    def new_socket(self):
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            sock.bind((self.bind_ip, 0))
            sock.setblocking(False)
            return sock
        except BaseException:
            sock.close()
            raise

    def frame(self, kind, channel=0, target=RELAY, payload=b"", message=0, index=0, count=1):
        self.sequence += 1
        return Frame(kind, channel, self.credential.peer, target, self.credential.room,
                     self.sequence, message, index, count, payload).encode(self.credential.secret, b"up")

    def emit(self, wire):
        try:
            self.socket.sendto(wire, self.relay)
        except OSError:
            self.stats["send_dropped"] += 1

    def rebind(self):
        replacement = self.new_socket()
        self.socket.close()
        self.socket = replacement
        self.bound, self.failed = False, False
        self.nonce, self.challenge = secrets.token_bytes(16), b""
        self.started, self.last_hello = self.clock(), -1e20
        self.queued.clear()

    def update_credential(self, credential: Credential):
        if (credential.room, credential.peer, credential.secret, credential.members) != (
                self.credential.room, self.credential.peer, self.credential.secret, self.credential.members):
            raise Invalid("allocation identity cannot change")
        if not credential.channels or len(set(credential.channels)) != len(credential.channels) or any(type(c) is not int or c not in (1, 2, 3) for c in credential.channels):
            raise Invalid("invalid channel grant")
        self.credential = credential
        self.queued.clear()

    def send(self, target: int, channel: int, payload: bytes) -> bool:
        if self.closed or self.failed or not self.bound or target not in self.credential.members or target == self.credential.peer or channel not in self.credential.channels:
            self.stats["send_refused"] += 1
            return False
        if not isinstance(payload, bytes) or len(payload) > MAX_DATAGRAM:
            self.stats["oversized"] += 1
            return False
        count = max(1, (len(payload) + FRAGMENT_BYTES - 1) // FRAGMENT_BYTES)
        if len(self.queued) + count > self.MAX_QUEUED:
            self.stats["queue_full"] += 1
            return False
        self.message += 1
        now = self.clock()
        for index in range(count):
            wire = self.frame(Kind.DATA, channel, target, payload[index * FRAGMENT_BYTES:(index + 1) * FRAGMENT_BYTES], self.message, index, count)
            self.queued.append((now, wire))
        return True

    def receive(self, wire, source, now):
        try:
            if source != self.relay:
                raise Invalid("wrong relay source")
            frame = Frame.verify(wire, self.credential.secret, b"down")
            if frame.room != self.credential.room or frame.target != self.credential.peer:
                raise Invalid("wrong allocation")
            if frame.kind == Kind.FORWARD:
                if not self.bound or frame.source not in self.credential.members or frame.channel not in self.credential.channels:
                    raise Invalid("unallocated peer or channel")
            elif frame.kind not in (Kind.CHALLENGE, Kind.BOUND, Kind.ALIVE) or frame.source != RELAY:
                raise Invalid("wrong server direction")
            if not self.replay.accept(frame.sequence):
                raise Invalid("replayed server frame")
            if frame.kind == Kind.CHALLENGE:
                if self.bound or len(frame.payload) != 48 or frame.payload[:16] != self.nonce:
                    raise Invalid("unexpected challenge")
                self.challenge = frame.payload
                self.emit(self.frame(Kind.PROVE, payload=self.challenge))
            elif frame.kind == Kind.BOUND:
                if not self.challenge or frame.payload != self.nonce:
                    raise Invalid("unexpected binding")
                self.bound, self.last_remote, self.last_keepalive = True, now, now
                self.stats["bound"] += 1
            elif frame.kind == Kind.ALIVE:
                if not self.bound or frame.payload != self.nonce:
                    raise Invalid("unexpected heartbeat")
                self.last_remote = now
            else:
                self.last_remote = now
                payload = self.reassembly.add(frame, now)
                if payload is not None:
                    if len(self.received) < 64:
                        self.received.append((frame.source, frame.channel, payload))
                        self.stats["delivered"] += 1
                    else:
                        self.stats["receive_full"] += 1
        except (Invalid, ValueError):
            self.stats["rejected"] += 1

    def step(self):
        if self.closed or self.failed:
            return
        now = self.clock()
        for _ in range(64):
            try:
                wire, source = self.socket.recvfrom(MAX_WIRE + 1)
            except BlockingIOError:
                break
            except OSError:
                self.stats["receive_error"] += 1
                break
            self.receive(wire, source, now)
        if self.bound and now - self.last_remote >= 12:
            self.bound, self.started, self.last_hello = False, now, -1e20
            self.nonce, self.challenge = secrets.token_bytes(16), b""
            self.queued.clear()
        if not self.bound:
            if now - self.started >= self.HANDSHAKE_TTL:
                self.failed = True
                self.stats["handshake_timeout"] += 1
            elif now - self.last_hello >= 1:
                self.last_hello = now
                self.emit(self.frame(Kind.HELLO, payload=self.nonce + bytes(32)))
            return
        if now - self.last_keepalive >= 5:
            self.last_keepalive = now
            self.emit(self.frame(Kind.KEEPALIVE, payload=self.nonce))
        for _ in range(64):
            if not self.queued:
                break
            queued, wire = self.queued[0]
            if now - queued >= self.QUEUE_TTL:
                self.queued.popleft()
                self.stats["queue_expired"] += 1
                continue
            if not self.pacing.take(len(wire), now) or not self.packet_pacing.take(1, now):
                break
            self.queued.popleft()
            self.emit(wire)
        self.reassembly.expire(now)

    def close(self):
        if self.closed:
            return
        self.closed = True
        self.socket.close()
        self.queued.clear()
        self.received.clear()
        self.reassembly = Reassembly()


class LocalAdapter:
    """One loopback proxy endpoint per remote peer/channel preserves opaque datagrams."""
    def __init__(self, peer: Peer, applications: dict[int, tuple]):
        self.peer, self.applications = peer, dict(applications)
        self.proxies, self.addresses = {}, {}
        self.stats = collections.Counter()
        self.closed = False
        try:
            if set(applications) != set(peer.credential.channels):
                raise Invalid("one application socket per allocated channel required")
            for address in applications.values():
                if not ipaddress.IPv4Address(address[0]).is_loopback or not 1 <= address[1] <= 65535:
                    raise Invalid("application endpoint must be loopback")
            for remote in peer.credential.members:
                if remote == peer.credential.peer:
                    continue
                for channel in peer.credential.channels:
                    sock = udp_socket()
                    self.proxies[(remote, channel)] = sock
                    self.addresses[(remote, channel)] = sock.getsockname()
        except BaseException:
            self.close()
            raise

    def step(self):
        if self.closed:
            return
        budget = 64
        for (remote, channel), sock in self.proxies.items():
            while budget:
                try:
                    payload, source = sock.recvfrom(MAX_DATAGRAM + 1)
                except BlockingIOError:
                    break
                except OSError:
                    self.stats["receive_error"] += 1
                    break
                budget -= 1
                if source != self.applications[channel]:
                    self.stats["wrong_local_source"] += 1
                elif not self.peer.send(remote, channel, payload):
                    self.stats["send_refused"] += 1
        self.peer.step()
        while self.peer.received:
            remote, channel, payload = self.peer.received.popleft()
            try:
                self.proxies[(remote, channel)].sendto(payload, self.applications[channel])
                self.stats["delivered"] += 1
            except OSError:
                self.stats["delivery_dropped"] += 1

    def close(self):
        if self.closed:
            return
        self.closed = True
        for sock in self.proxies.values():
            sock.close()
        self.peer.close()
