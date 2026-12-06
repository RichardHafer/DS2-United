"""Validate the credential response obtained over the authenticated master connection."""
import base64
import ipaddress
import json
import hmac
from dataclasses import dataclass

if __package__:
    from .protocol import Credential, Invalid
else:
    from protocol import Credential, Invalid


@dataclass(frozen=True)
class Provisioned:
    credential: Credential
    endpoint: tuple
    roster: tuple
    expires_in: int


@dataclass(frozen=True)
class Bootstrap:
    credential: Credential
    endpoint: tuple
    expires_in: int
    stage: str
    route: str


def parse_bootstrap(value, expected_lobby, expected_reservation, expected_peer):
    def require(condition):
        if not condition:
            raise Invalid("invalid bootstrap control response")
    require(isinstance(value, dict) and value.get("protocol") == "united-relay-bootstrap-1" and
            isinstance(expected_lobby, str) and 0 < len(expected_lobby) <= 96 and isinstance(expected_reservation, str) and
            0 < len(expected_reservation) <= 96 and value.get("lobby") == expected_lobby and value.get("reservation") == expected_reservation)
    require(type(expected_peer) is int and expected_peer in (0, 1) and type(value.get("peer")) is int and value["peer"] == expected_peer and
            type(value.get("remote_peer")) is int and value["remote_peer"] == 1 - expected_peer)
    room, secret = value.get("room"), value.get("secret")
    require(isinstance(room, str) and len(room) == 32 and all(c in "0123456789abcdef" for c in room))
    require(isinstance(secret, str) and len(secret) == 43 and all(c.isascii() and (c.isalnum() or c in "-_") for c in secret))
    decoded = base64.urlsafe_b64decode(secret + "=")
    require(len(decoded) == 32 and base64.urlsafe_b64encode(decoded).rstrip(b"=").decode() == secret)
    require(value.get("members") == [0, 1] and all(type(p) is int for p in value["members"]) and
            value.get("channels") == [3] and type(value["channels"][0]) is int)
    route = value.get("route")
    require(isinstance(route, dict) and route.get("kind") == "relay" and route.get("room") == room and type(route.get("peer")) is int and
            route["peer"] == 1 and route.get("endpoint") == f"relay/{room}/1")
    stage, ttl, endpoint = value.get("stage"), value.get("expires_in"), value.get("endpoint")
    require(stage in ("pending", "admitted_lobby") and type(ttl) is int and 1 <= ttl <= (20 if stage == "pending" else 45))
    require(isinstance(endpoint, dict) and isinstance(endpoint.get("ip"), str) and type(endpoint.get("port")) is int and 1024 <= endpoint["port"] <= 65535)
    try:
        address = ipaddress.IPv4Address(endpoint["ip"])
    except ipaddress.AddressValueError:
        raise Invalid("invalid bootstrap relay endpoint") from None
    require(str(address) == endpoint["ip"] and not address.is_unspecified and int(address) < 0xE0000000)
    return Bootstrap(Credential(bytes.fromhex(room), expected_peer, decoded, (0, 1), (3,)),
                     (str(address), endpoint["port"]), ttl, stage, route["endpoint"])


def bootstrap_proof(key, payload, lobby, reservation, room, challenge, machine):
    def require(condition):
        if not condition:
            raise Invalid("invalid bootstrap challenge")
    require(isinstance(payload, str) and len(payload) <= 1024 and type(machine) is int and 1 <= machine <= 7)
    def unique(pairs):
        output = {}
        for field, value in pairs:
            require(field not in output)
            output[field] = value
        return output
    try:
        raw = base64.urlsafe_b64decode(payload + "=" * (-len(payload) % 4))
        require(base64.urlsafe_b64encode(raw).rstrip(b"=").decode() == payload)
        claims = json.loads(raw, object_pairs_hook=unique)
        secret = base64.urlsafe_b64decode(key + "=" * (-len(key) % 4))
        require(len(secret) == 32 and base64.urlsafe_b64encode(secret).rstrip(b"=").decode() == key)
    except (ValueError, TypeError):
        raise Invalid("invalid bootstrap challenge encoding") from None
    expected = {"lobby": lobby, "reservation": reservation, "id": challenge, "machine": machine,
                "endpoint": f"relay/{room}/1", "relay_room": room, "relay_peer": 1}
    require(claims == expected and type(claims.get("machine")) is int and type(claims.get("relay_peer")) is int)
    return base64.urlsafe_b64encode(hmac.digest(secret, payload.encode("ascii"), "sha256")).rstrip(b"=").decode()


def parse_response(value, expected_lobby, expected_match, expected_machine):
    def require(condition):
        if not condition:
            raise Invalid("invalid relay control response")
    require(isinstance(expected_lobby, str) and 0 < len(expected_lobby) <= 96 and all(32 <= ord(c) < 127 for c in expected_lobby))
    require(isinstance(value, dict) and value.get("protocol") == "united-relay-1" and
            value.get("lobby") == expected_lobby and value.get("match_id") == expected_match)
    require(type(expected_machine) is int and 0 <= expected_machine <= 7)
    require(isinstance(expected_match, str) and len(expected_match) == 16 and expected_match != "0" * 16 and
            all(c in "0123456789abcdef" for c in expected_match))
    room, secret = value.get("room"), value.get("secret")
    require(isinstance(room, str) and len(room) == 32 and all(c in "0123456789abcdef" for c in room))
    require(isinstance(secret, str) and len(secret) == 43 and all(c.isascii() and (c.isalnum() or c in "-_") for c in secret))
    decoded = base64.urlsafe_b64decode(secret + "=")
    require(len(decoded) == 32 and base64.urlsafe_b64encode(decoded).rstrip(b"=").decode() == secret)
    members, channels, own = value.get("members"), value.get("channels"), value.get("peer")
    require(isinstance(members, list) and 2 <= len(members) <= 8 and
            all(type(member) is int for member in members) and members == list(range(len(members))))
    require(type(own) is int and own in members)
    phase = value.get("phase")
    require(phase in ("loading", "playing", "results") and isinstance(channels, list) and
            all(type(channel) is int for channel in channels) and channels == ([2, 3] if phase == "results" else [1, 2, 3]))
    roster = value.get("roster")
    require(isinstance(roster, list) and len(roster) == len(members))
    machines = []
    for peer, row in enumerate(roster):
        require(isinstance(row, dict) and type(row.get("peer")) is int and row["peer"] == peer and
                type(row.get("machine")) is int and 0 <= row["machine"] <= 7)
        machines.append(row["machine"])
    require(machines[0] == 0 and len(set(machines)) == len(machines) and machines[own] == expected_machine)
    endpoint, expires = value.get("endpoint"), value.get("expires_in")
    require(isinstance(endpoint, dict) and isinstance(endpoint.get("ip"), str) and
            type(endpoint.get("port")) is int and 1024 <= endpoint["port"] <= 65535)
    try:
        address = ipaddress.IPv4Address(endpoint["ip"])
    except ipaddress.AddressValueError:
        raise Invalid("invalid relay endpoint") from None
    require(str(address) == endpoint["ip"] and not address.is_unspecified and int(address) < 0xE0000000)
    require(type(expires) is int and 1 <= expires <= 45)
    return Provisioned(Credential(bytes.fromhex(room), own, decoded, tuple(members), tuple(channels)),
                       (str(address), endpoint["port"]), tuple(machines), expires)
