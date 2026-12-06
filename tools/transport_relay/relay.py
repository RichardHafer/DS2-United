"""Provisioned UDP forwarding only. No public allocation or arbitrary destination API."""
from __future__ import annotations

import collections
import hmac
import secrets
import select
import socket
import threading
import time
from dataclasses import dataclass, field, replace

if __package__:
    from .protocol import Bucket, Channel, Credential, Frame, Invalid, Kind, MAX_WIRE, RELAY, ReplayWindow
else:
    from protocol import Bucket, Channel, Credential, Frame, Invalid, Kind, MAX_WIRE, RELAY, ReplayWindow


@dataclass
class Participant:
    credential: Credential
    incoming: ReplayWindow = field(default_factory=ReplayWindow)
    sequence: int = 0
    endpoint: tuple | None = None
    seen: float = 0
    pending: tuple | None = None
    control: Bucket | None = None
    data: Bucket | None = None
    packets: Bucket | None = None


class Directory:
    MAX_ROOMS, MAX_LIFETIME, ENDPOINT_TTL, CHALLENGE_TTL = 128, 600, 15, 3

    def __init__(self, clock=time.monotonic):
        self.clock = clock
        self.rooms = {}
        self.lock = threading.RLock()
        self.stats = collections.Counter()
        self.ingress = Bucket(4 * 1024**2, 1024**2, clock())
        self.ingress_packets = Bucket(8000, 2000, clock())

    def allocate(self, members: int, lifetime=60, channels=(3,)) -> tuple[bytes, tuple[Credential, ...]]:
        """Trusted control-plane call; never exposed over the unauthenticated UDP listener."""
        if type(members) is not int or not 2 <= members <= 8 or type(lifetime) is not int or not 1 <= lifetime <= self.MAX_LIFETIME:
            raise Invalid("invalid room allocation")
        if not channels or len(set(channels)) != len(channels) or any(type(c) is not int or c not in (1, 2, 3) for c in channels):
            raise Invalid("invalid channel grant")
        with self.lock:
            now = self.clock()
            self.expire(now)
            if len(self.rooms) >= self.MAX_ROOMS:
                raise Invalid("room limit")
            room = secrets.token_bytes(16)
            credentials = tuple(Credential(room, peer, secrets.token_bytes(32), tuple(range(members)), tuple(channels)) for peer in range(members))
            peers = {c.peer: Participant(c, control=Bucket(2, 4, now), data=Bucket(262144, 65536, now), packets=Bucket(500, 128, now)) for c in credentials}
            self.rooms[room] = {"expires": now + lifetime, "peers": peers, "data": Bucket(2 * 1024**2, 524288, now)}
            self.stats["allocated"] += 1
            return room, credentials

    def authorize(self, room: bytes, peer: int, channels: tuple[int, ...]) -> Credential:
        """Trusted admission callback grants game/data only after successful admission."""
        if not channels or len(set(channels)) != len(channels) or any(type(c) is not int or c not in (1, 2, 3) for c in channels):
            raise Invalid("invalid channel grant")
        with self.lock:
            self.expire(self.clock())
            if room not in self.rooms or peer not in self.rooms[room]["peers"]:
                raise Invalid("allocation unavailable")
            participant = self.rooms[room]["peers"][peer]
            participant.credential = replace(participant.credential, channels=channels)
            return participant.credential

    def revoke(self, room: bytes, peer: int):
        with self.lock:
            if room in self.rooms:
                self.rooms[room]["peers"].pop(peer, None)

    def credential(self, room: bytes, peer: int) -> Credential:
        with self.lock:
            self.expire(self.clock())
            if room not in self.rooms or peer not in self.rooms[room]["peers"]:
                raise Invalid("allocation unavailable")
            return self.rooms[room]["peers"][peer].credential

    def remaining(self, room: bytes) -> float:
        with self.lock:
            self.expire(self.clock())
            return max(0, self.rooms[room]["expires"] - self.clock()) if room in self.rooms else 0

    def all_bound(self, room: bytes) -> bool:
        with self.lock:
            self.expire(self.clock())
            return room in self.rooms and bool(self.rooms[room]["peers"]) and all(peer.endpoint for peer in self.rooms[room]["peers"].values())

    def shorten(self, room: bytes, remaining: float):
        if not 0 < remaining <= self.MAX_LIFETIME:
            raise Invalid("invalid remaining lifetime")
        with self.lock:
            self.expire(self.clock())
            if room not in self.rooms:
                raise Invalid("allocation unavailable")
            self.rooms[room]["expires"] = min(self.rooms[room]["expires"], self.clock() + remaining)

    def renew(self, room: bytes, lifetime=60):
        if type(lifetime) is not int or not 1 <= lifetime <= self.MAX_LIFETIME:
            raise Invalid("invalid room lifetime")
        with self.lock:
            self.expire(self.clock())
            if room not in self.rooms:
                raise Invalid("room expired")
            self.rooms[room]["expires"] = self.clock() + lifetime

    def close(self, room: bytes):
        with self.lock:
            self.rooms.pop(room, None)

    def expire(self, now):
        for room, state in list(self.rooms.items()):
            if now >= state["expires"]:
                del self.rooms[room]
                self.stats["expired"] += 1
                continue
            for peer in state["peers"].values():
                if peer.endpoint and now - peer.seen >= self.ENDPOINT_TTL:
                    peer.endpoint = None
                if peer.pending and now >= peer.pending[2]:
                    peer.pending = None

    def output(self, peer, kind, channel, source, payload=b"", message=0, index=0, count=1):
        peer.sequence += 1
        return Frame(kind, channel, source, peer.credential.peer, peer.credential.room,
                     peer.sequence, message, index, count, payload).encode(peer.credential.secret, b"down")

    def receive(self, wire: bytes, address: tuple) -> list[tuple[bytes, tuple]]:
        with self.lock:
            now = self.clock()
            self.expire(now)
            if not self.ingress_packets.take(1, now) or not self.ingress.take(len(wire), now):
                self.stats["ingress_limit"] += 1
                return []
            try:
                frame = Frame.peek(wire)
                room = self.rooms.get(frame.room)
                peer = room["peers"].get(frame.source) if room else None
                if not peer:
                    raise Invalid("unknown allocation")
                Frame.verify(wire, peer.credential.secret, b"up")
                if not peer.incoming.accept(frame.sequence):
                    raise Invalid("replayed frame")
                if frame.kind not in (Kind.HELLO, Kind.PROVE, Kind.KEEPALIVE, Kind.DATA):
                    raise Invalid("wrong direction")
                if frame.kind != Kind.DATA and (frame.target != RELAY or not peer.control.take(1, now)):
                    raise Invalid("invalid control destination or quota")
                if frame.kind == Kind.HELLO:
                    if len(frame.payload) != 48 or frame.payload[16:] != bytes(32):
                        raise Invalid("invalid hello")
                    challenge = frame.payload[:16] + secrets.token_bytes(32)
                    peer.pending = (address, challenge, now + self.CHALLENGE_TTL)
                    self.stats["challenged"] += 1
                    return [(self.output(peer, Kind.CHALLENGE, 0, RELAY, challenge), address)]
                if frame.kind == Kind.PROVE:
                    if not peer.pending or peer.pending[0] != address or not hmac.compare_digest(peer.pending[1], frame.payload):
                        raise Invalid("unproven endpoint")
                    peer.endpoint, peer.seen, peer.pending = address, now, None
                    self.stats["bound"] += 1
                    return [(self.output(peer, Kind.BOUND, 0, RELAY, frame.payload[:16]), address)]
                if peer.endpoint != address:
                    raise Invalid("source endpoint mismatch")
                if frame.kind == Kind.KEEPALIVE:
                    if len(frame.payload) != 16:
                        raise Invalid("invalid keepalive")
                    peer.seen = now
                    return [(self.output(peer, Kind.ALIVE, 0, RELAY, frame.payload), address)]
                destination = room["peers"].get(frame.target)
                if not destination or not destination.endpoint or frame.channel not in peer.credential.channels or frame.channel not in destination.credential.channels:
                    raise Invalid("unavailable destination or channel")
                if not peer.packets.take(1, now) or not peer.data.take(len(wire), now) or not room["data"].take(len(wire), now):
                    raise Invalid("data quota")
                peer.seen = now
                outgoing = self.output(destination, Kind.FORWARD, frame.channel, frame.source,
                                       frame.payload, frame.message, frame.index, frame.count)
                self.stats["forwarded"] += 1
                return [(outgoing, destination.endpoint)]
            except (Invalid, ValueError):
                self.stats["rejected"] += 1
                return []


class Server:
    def __init__(self, address=("127.0.0.1", 0), directory=None):
        self.directory = directory or Directory()
        self.socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            self.socket.bind(address)
            self.socket.setblocking(False)
        except BaseException:
            self.socket.close()
            raise
        self.address = self.socket.getsockname()
        self.stopping = threading.Event()
        self.thread = None

    def start(self):
        if self.thread is not None:
            raise RuntimeError("server already started")
        self.thread = threading.Thread(target=self.run, name="United relay loopback", daemon=True)
        self.thread.start()
        return self

    def run(self):
        while not self.stopping.is_set():
            readable, _, _ = select.select([self.socket], [], [], 0.02)
            if not readable:
                with self.directory.lock:
                    self.directory.expire(self.directory.clock())
                continue
            for _ in range(64):
                try:
                    wire, address = self.socket.recvfrom(MAX_WIRE + 1)
                except BlockingIOError:
                    break
                except OSError:
                    self.directory.stats["receive_error"] += 1
                    break
                for response, target in self.directory.receive(wire, address):
                    try:
                        self.socket.sendto(response, target)
                    except (BlockingIOError, OSError):
                        self.directory.stats["send_dropped"] += 1

    def close(self):
        self.stopping.set()
        if self.thread:
            self.thread.join(timeout=2)
        self.socket.close()
        with self.directory.lock:
            self.directory.rooms.clear()

    def __enter__(self):
        return self.start()

    def __exit__(self, *args):
        self.close()
