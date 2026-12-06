"""Bounded authenticated UDP envelopes for the isolated transport prototype."""
from __future__ import annotations

import hmac
import ipaddress
import struct
from dataclasses import dataclass, field
from enum import IntEnum


class Kind(IntEnum):
    HELLO = 1
    CHALLENGE = 2
    PROVE = 3
    BOUND = 4
    KEEPALIVE = 5
    DATA = 6
    FORWARD = 7
    ALIVE = 8


class Channel(IntEnum):
    CONTROL = 0
    GAME = 1
    DATA = 2
    LOBBY = 3


class Policy(IntEnum):
    DIRECT_ONLY = 0
    PRIVATE_LAN = 1
    RELAY = 2


MAGIC, VERSION, RELAY = b"U2RL", 1, 255
HEADER = struct.Struct("!4sBBBBB16sQQBBH")
TAG_BYTES, FRAGMENT_BYTES, MAX_DATAGRAM = 32, 1024, 8192
MAX_FRAGMENTS, MAX_WIRE, REPLAY_BITS = 8, HEADER.size + FRAGMENT_BYTES + TAG_BYTES, 256
assert MAX_WIRE <= 1200


class Invalid(ValueError):
    pass


def key_for(secret: bytes, direction: bytes, channel: int) -> bytes:
    if len(secret) != 32 or direction not in (b"up", b"down") or channel not in range(4):
        raise Invalid("invalid key context")
    return hmac.digest(secret, b"United relay v1/" + direction + bytes([channel]), "sha256")


@dataclass(frozen=True)
class Frame:
    kind: int
    channel: int
    source: int
    target: int
    room: bytes
    sequence: int
    message: int = 0
    index: int = 0
    count: int = 1
    payload: bytes = b""

    def body(self) -> bytes:
        if self.kind not in set(Kind) or self.channel not in range(4) or len(self.room) != 16:
            raise Invalid("invalid frame identity")
        if self.source not in (*range(8), RELAY) or self.target not in (*range(8), RELAY):
            raise Invalid("invalid peer")
        if not 0 < self.sequence < 2**64 or not 0 <= self.message < 2**64:
            raise Invalid("invalid sequence")
        if not 1 <= self.count <= MAX_FRAGMENTS or not 0 <= self.index < self.count or len(self.payload) > FRAGMENT_BYTES:
            raise Invalid("invalid fragment")
        if self.kind in (Kind.DATA, Kind.FORWARD):
            if not self.channel or not self.message or self.source == RELAY or self.target == RELAY or self.source == self.target:
                raise Invalid("invalid data binding")
            if self.index + 1 < self.count and len(self.payload) != FRAGMENT_BYTES:
                raise Invalid("short middle fragment")
            if self.count > 1 and not self.payload:
                raise Invalid("empty final fragment")
        elif self.channel or self.message or self.index or self.count != 1:
            raise Invalid("invalid control frame")
        return HEADER.pack(MAGIC, VERSION, self.kind, self.channel, self.source, self.target,
                           self.room, self.sequence, self.message, self.index, self.count, len(self.payload)) + self.payload

    def encode(self, secret: bytes, direction: bytes) -> bytes:
        body = self.body()
        return body + hmac.digest(key_for(secret, direction, self.channel), body, "sha256")

    @staticmethod
    def peek(wire: bytes) -> "Frame":
        if not HEADER.size + TAG_BYTES <= len(wire) <= MAX_WIRE:
            raise Invalid("invalid wire size")
        magic, version, kind, channel, source, target, room, sequence, message, index, count, size = HEADER.unpack_from(wire)
        if magic != MAGIC or version != VERSION or len(wire) != HEADER.size + size + TAG_BYTES:
            raise Invalid("invalid wire header")
        frame = Frame(kind, channel, source, target, room, sequence, message, index, count, wire[HEADER.size:-TAG_BYTES])
        frame.body()
        return frame

    @staticmethod
    def verify(wire: bytes, secret: bytes, direction: bytes) -> "Frame":
        frame = Frame.peek(wire)
        expected = hmac.digest(key_for(secret, direction, frame.channel), wire[:-TAG_BYTES], "sha256")
        if not hmac.compare_digest(wire[-TAG_BYTES:], expected):
            raise Invalid("invalid authentication")
        return frame


class ReplayWindow:
    def __init__(self):
        self.highest, self.bits = 0, 0

    def accept(self, sequence: int) -> bool:
        if not 0 < sequence < 2**64:
            return False
        if sequence > self.highest:
            shift = min(REPLAY_BITS, sequence - self.highest)
            self.bits = ((self.bits << shift) | 1) & ((1 << REPLAY_BITS) - 1)
            self.highest = sequence
            return True
        distance = self.highest - sequence
        if distance >= REPLAY_BITS or self.bits & (1 << distance):
            return False
        self.bits |= 1 << distance
        return True


class Bucket:
    def __init__(self, rate: float, burst: float, now: float):
        self.rate, self.burst, self.tokens, self.last = rate, burst, burst, now

    def take(self, amount: float, now: float) -> bool:
        self.tokens = min(self.burst, self.tokens + max(0, now - self.last) * self.rate)
        self.last = now
        if self.tokens < amount:
            return False
        self.tokens -= amount
        return True


@dataclass(frozen=True)
class Credential:
    room: bytes
    peer: int
    secret: bytes = field(repr=False)
    members: tuple[int, ...]
    channels: tuple[int, ...] = (1, 2, 3)


def direct_allowed(ip: str, policy: Policy = Policy.DIRECT_ONLY, *, same_public_ip=False) -> bool:
    """Private candidates require deliberate LAN selection and matching observed public identity."""
    try:
        address = ipaddress.IPv4Address(ip)
    except ipaddress.AddressValueError:
        return False
    private = any(address in ipaddress.IPv4Network(network) for network in
                  ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16"))
    if policy == Policy.RELAY:
        return False
    if private:
        return policy == Policy.PRIVATE_LAN and same_public_ip
    return address.is_global and not address.is_multicast


class Reassembly:
    MAX_PENDING, MAX_BYTES, TTL = 32, 65536, 1.0

    def __init__(self):
        self.pending = {}
        self.bytes = 0
        self.messages = {}

    def expire(self, now: float):
        for key, entry in list(self.pending.items()):
            if now - entry[0] >= self.TTL:
                self.bytes -= sum(map(len, entry[2].values()))
                del self.pending[key]

    def add(self, frame: Frame, now: float):
        self.expire(now)
        key = (frame.source, frame.channel, frame.message)
        entry = self.pending.get(key)
        if entry is None:
            if len(self.pending) >= self.MAX_PENDING or self.bytes + len(frame.payload) > self.MAX_BYTES:
                return None
            # Completed or abandoned message identities cannot be reconstructed twice.
            seen = self.messages.setdefault((frame.source, frame.channel), ReplayWindow())
            if not seen.accept(frame.message):
                return None
            entry = [now, frame.count, {}]
            self.pending[key] = entry
        if frame.count != entry[1] or frame.index in entry[2] or self.bytes + len(frame.payload) > self.MAX_BYTES:
            return None
        entry[2][frame.index] = frame.payload
        self.bytes += len(frame.payload)
        if len(entry[2]) != entry[1]:
            return None
        payload = b"".join(entry[2][index] for index in range(entry[1]))
        self.bytes -= len(payload)
        del self.pending[key]
        return payload
