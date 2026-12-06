"""Optional co-located control adapter. The master Directory lock owns these records."""
from __future__ import annotations

import base64
import ipaddress
import math
from dataclasses import dataclass


class RelayRejected(ValueError):
    def __init__(self, status, reason):
        self.status, self.reason = status, reason
        super().__init__(reason)


def require(condition, reason, status=409):
    if not condition:
        raise RelayRejected(status, reason)


def match_id(value):
    require(isinstance(value, str) and len(value) == 16 and
            all(c in "0123456789abcdef" for c in value) and value != "0" * 16, "invalid match_id", 400)
    return value


@dataclass
class Allocation:
    room: bytes
    epoch: str
    owner_id: str
    members: tuple
    expires: float
    active: bool = True
    reason: str = "active"


@dataclass
class Bootstrap:
    room: bytes
    lobby: str
    reservation: str
    owner_id: str
    client_id: str
    expires: float
    stage: str = "pending"


class RelayControl:
    MAX_EPOCHS = 64
    MAX_BOOTSTRAPS = 1024

    def __init__(self, directory, endpoint, *, enabled=False):
        address = ipaddress.IPv4Address(endpoint[0])
        require(not address.is_multicast and not address.is_unspecified and int(address) < 0xE0000000 and
                type(endpoint[1]) is int and 1024 <= endpoint[1] <= 65535, "invalid configured relay endpoint", 400)
        self.directory, self.endpoint, self.enabled = directory, (str(address), endpoint[1]), enabled is True
        self.allocations = {}
        self.bootstraps = {}

    def available(self):
        require(self.enabled, "relay control disabled", 404)

    @staticmethod
    def snapshot(lobby, owner_id):
        members = [(owner_id, 0, "host")]
        machines = {0}
        for client, seats in lobby["members"].items():
            machine = lobby["member_machines"].get(client)
            reservation = lobby["member_reservations"].get(client)
            require(seats == 1 and type(machine) is int and 1 <= machine <= 7 and machine not in machines and reservation,
                    "relay requires unique admitted single-player machines")
            machines.add(machine)
            members.append((client, machine, reservation))
        require(2 <= len(members) <= 8, "relay requires at least two admitted players")
        return tuple(sorted(members, key=lambda member: member[1]))

    def withdraw(self, lobby_id, reason):
        allocation = self.allocations.get(lobby_id)
        if allocation:
            self.directory.close(allocation.room)
            allocation.active, allocation.reason = False, reason

    def sweep(self, lobbies, live_ids, now, reservations=None):
        for rid, bootstrap in list(self.bootstraps.items()):
            lobby = lobbies.get(bootstrap.lobby)
            live = lobby is not None and bootstrap.owner_id in live_ids and bootstrap.client_id in live_ids
            if bootstrap.stage == "pending":
                live = live and reservations is not None and rid in reservations and reservations[rid].get("bootstrap_room") == bootstrap.room.hex()
            else:
                live = live and lobby["member_reservations"].get(bootstrap.client_id) == rid
            if not live or now >= bootstrap.expires or (bootstrap.stage != "closed" and not self.directory.remaining(bootstrap.room)):
                self.directory.close(bootstrap.room)
                del self.bootstraps[rid]
        for lobby_id, allocation in list(self.allocations.items()):
            lobby = lobbies.get(lobby_id)
            if lobby is None:
                self.withdraw(lobby_id, "lobby ended")
                del self.allocations[lobby_id]
                continue
            if not allocation.active:
                continue
            try:
                valid = allocation.members == self.snapshot(lobby, allocation.owner_id)
            except RelayRejected:
                valid = False
            if not valid or any(member[0] not in live_ids for member in allocation.members):
                self.withdraw(lobby_id, "frozen membership changed")
            elif now >= allocation.expires or not self.directory.remaining(allocation.room):
                self.withdraw(lobby_id, "allocation expired")

    def provision(self, lobby, owner_id, epoch, expected_members, now):
        self.available()
        epoch = match_id(epoch)
        require(isinstance(expected_members, list) and len(expected_members) <= 7 and
                all(isinstance(item, str) for item in expected_members) and len(set(expected_members)) == len(expected_members),
                "invalid expected members", 400)
        require(set(expected_members) == set(lobby["members"]), "admitted roster changed")
        members = self.snapshot(lobby, owner_id)
        allocation = self.allocations.get(lobby["id"])
        if allocation and allocation.epoch == epoch:
            require(allocation.active and allocation.members == members and self.directory.remaining(allocation.room), "match allocation ended")
            return self.credential(lobby, owner_id, epoch, now)
        require(not allocation or not allocation.active, "another match allocation is active")
        require(lobby["phase"] == "waiting", "provisioning requires waiting phase")
        epochs = lobby.setdefault("relay_epochs", set())
        require(epoch not in epochs, "match epoch already used")
        require(len(epochs) < self.MAX_EPOCHS, "lobby relay epoch limit reached")
        lease = max(1, int(math.ceil(lobby["expires"] - now)))
        room = None
        try:
            # One registry lock makes the initial grant atomic with respect to UDP processing.
            with self.directory.lock:
                room, credentials = self.directory.allocate(len(members), lifetime=lease)
                self.directory.shorten(room, lobby["expires"] - now)
                for credential in credentials:
                    self.directory.authorize(room, credential.peer, (1, 2, 3))
        except ValueError:
            if room:
                self.directory.close(room)
            raise RelayRejected(503, "relay allocation unavailable") from None
        self.allocations[lobby["id"]] = Allocation(room, epoch, owner_id, members, min(lobby["expires"], now + lease))
        epochs.add(epoch)
        lobby["phase"] = "loading"
        return self.credential(lobby, owner_id, epoch, now)

    def credential(self, lobby, client_id, epoch, now):
        self.available()
        epoch = match_id(epoch)
        allocation = self.allocations.get(lobby["id"])
        require(allocation and allocation.epoch == epoch and allocation.active, "match allocation unavailable")
        index = next((index for index, member in enumerate(allocation.members) if member[0] == client_id), None)
        require(index is not None, "not an admitted frozen participant", 403)
        require(lobby["phase"] in ("loading", "playing", "results"), "match is not active")
        try:
            credential = self.directory.credential(allocation.room, index)
            remaining = min(allocation.expires - now, lobby["expires"] - now, self.directory.remaining(allocation.room))
            require(remaining > 0, "allocation expired")
        except ValueError:
            self.withdraw(lobby["id"], "allocation expired")
            raise RelayRejected(409, "match allocation unavailable") from None
        return {"protocol": "united-relay-1", "lobby": lobby["id"], "match_id": epoch,
                "room": credential.room.hex(), "peer": credential.peer,
                "secret": base64.urlsafe_b64encode(credential.secret).rstrip(b"=").decode(),
                "members": list(credential.members), "channels": list(credential.channels),
                "roster": [{"peer": peer, "machine": member[1]} for peer, member in enumerate(allocation.members)],
                "endpoint": {"ip": self.endpoint[0], "port": self.endpoint[1]},
                "phase": lobby["phase"], "expires_in": int(math.ceil(remaining))}

    def check_phase(self, lobby, phase):
        allocation = self.allocations.get(lobby["id"])
        if not allocation:
            return
        if phase in ("checking", "waiting"):
            self.withdraw(lobby["id"], "returned to admission")
            return
        require(allocation.active, "match allocation unavailable")
        require(not (lobby["phase"] == "results" and phase != "results"), "results require a new match allocation")

    def heartbeat(self, lobby, now):
        for bootstrap in list(self.bootstraps.values()):
            if bootstrap.lobby != lobby["id"] or bootstrap.stage != "admitted_lobby":
                continue
            if lobby["member_reservations"].get(bootstrap.client_id) != bootstrap.reservation:
                self.directory.close(bootstrap.room)
                del self.bootstraps[bootstrap.reservation]
                continue
            try:
                self.directory.renew(bootstrap.room, max(1, int(math.ceil(lobby["expires"] - now))))
                self.directory.shorten(bootstrap.room, lobby["expires"] - now)
                bootstrap.expires = lobby["expires"]
            except ValueError:
                self.directory.close(bootstrap.room)
                del self.bootstraps[bootstrap.reservation]
        allocation = self.allocations.get(lobby["id"])
        if not allocation or not allocation.active:
            return
        try:
            require(self.snapshot(lobby, allocation.owner_id) == allocation.members, "frozen membership changed")
            with self.directory.lock:
                self.directory.renew(allocation.room, max(1, int(math.ceil(lobby["expires"] - now))))
                self.directory.shorten(allocation.room, lobby["expires"] - now)
                channels = (2, 3) if lobby["phase"] == "results" else (1, 2, 3)
                for peer in range(len(allocation.members)):
                    self.directory.authorize(allocation.room, peer, channels)
            allocation.expires = lobby["expires"]
        except ValueError:
            self.withdraw(lobby["id"], "frozen allocation no longer valid")

    def close(self, lobby, epoch):
        self.available()
        allocation = self.allocations.get(lobby["id"])
        require(allocation and allocation.epoch == match_id(epoch), "match allocation unavailable")
        self.withdraw(lobby["id"], "owner closed allocation")
        lobby["phase"] = "results"
        return {"closed": True}

    def status(self, lobby_id, now):
        allocation = self.allocations.get(lobby_id)
        if not allocation:
            return {"allocated": False}
        return {"allocated": allocation.active, "match_id": allocation.epoch, "reason": allocation.reason,
                "expires_in": max(0, int(math.ceil(allocation.expires - now))) if allocation.active else 0}

    def bootstrap(self, lobby, reservation, reservation_id, owner_id, client_id, caller_id, now):
        self.available()
        require(caller_id in (owner_id, client_id), "not a bootstrap participant", 403)
        existing = self.bootstraps.get(reservation_id)
        if not existing:
            require(reservation is not None and reservation["seats"] == 1, "bootstrap requires a live single-player reservation")
            require(lobby["phase"] == "waiting" and not reservation.get("challenge") and not reservation.get("bootstrap_room"), "reservation route already bound or closed")
            require(len(self.bootstraps) < self.MAX_BOOTSTRAPS, "bootstrap limit reached", 503)
            lease = min(reservation["expires"], lobby["expires"]) - now
            require(lease > 0, "reservation expired")
            room = None
            try:
                room, _ = self.directory.allocate(2, lifetime=max(1, int(math.ceil(lease))), channels=(3,))
                self.directory.shorten(room, lease)
            except ValueError:
                if room:
                    self.directory.close(room)
                raise RelayRejected(503, "bootstrap relay unavailable") from None
            existing = Bootstrap(room, lobby["id"], reservation_id, owner_id, client_id, now + lease)
            self.bootstraps[reservation_id] = existing
            reservation["bootstrap_room"] = room.hex()
        require(existing.lobby == lobby["id"] and existing.owner_id == owner_id and existing.client_id == client_id and existing.stage != "closed", "bootstrap generation unavailable")
        peer = 0 if caller_id == owner_id else 1
        try:
            credential = self.directory.credential(existing.room, peer)
            remaining = min(existing.expires - now, lobby["expires"] - now, self.directory.remaining(existing.room))
            require(remaining > 0, "bootstrap expired")
        except ValueError:
            raise RelayRejected(409, "bootstrap generation unavailable") from None
        room = existing.room.hex()
        return {"protocol": "united-relay-bootstrap-1", "lobby": lobby["id"], "reservation": reservation_id,
                "room": room, "peer": peer, "remote_peer": 1 - peer,
                "secret": base64.urlsafe_b64encode(credential.secret).rstrip(b"=").decode(),
                "members": [0, 1], "channels": [3], "stage": existing.stage,
                "endpoint": {"ip": self.endpoint[0], "port": self.endpoint[1]}, "expires_in": int(math.ceil(remaining)),
                "route": {"kind": "relay", "room": room, "peer": 1, "endpoint": f"relay/{room}/1"}}

    def bootstrap_list(self, lobby, now):
        self.available()
        return {"bootstraps": [{"reservation": entry.reservation, "room": entry.room.hex(), "stage": entry.stage,
                                "expires_in": max(0, int(math.ceil(min(entry.expires, lobby["expires"]) - now)))}
                               for entry in self.bootstraps.values() if entry.lobby == lobby["id"] and entry.stage != "closed"]}

    def admission_route(self, lobby, reservation, rid, data):
        room = reservation.get("bootstrap_room")
        if not room:
            require(not lobby.get("relay_required", False), "lobby requires relay bootstrap", 403)
            require("relay_room" not in data and "relay_peer" not in data, "reservation has no relay route", 403)
            return {}
        self.available()
        bootstrap = self.bootstraps.get(rid)
        require(bootstrap and bootstrap.stage == "pending" and bootstrap.lobby == lobby["id"] and bootstrap.room.hex() == room,
                "bootstrap route unavailable")
        require(data.get("relay_room") == room and type(data.get("relay_peer")) is int and data["relay_peer"] == 1 and
                data.get("endpoint") == f"relay/{room}/1", "bootstrap route binding mismatch", 403)
        require(self.directory.all_bound(bootstrap.room), "bootstrap relay endpoints are not validated")
        return {"relay_room": room, "relay_peer": 1}

    def admitted(self, lobby, reservation, rid, now):
        if not reservation.get("bootstrap_room"):
            return
        bootstrap = self.bootstraps.get(rid)
        require(bootstrap and bootstrap.stage == "pending", "bootstrap route unavailable")
        try:
            self.directory.renew(bootstrap.room, max(1, int(math.ceil(lobby["expires"] - now))))
            self.directory.shorten(bootstrap.room, lobby["expires"] - now)
        except ValueError:
            raise RelayRejected(409, "bootstrap route expired before admission") from None
        bootstrap.stage, bootstrap.expires = "admitted_lobby", lobby["expires"]

    def bootstrap_close(self, lobby, rid, room, epoch, now):
        self.available()
        bootstrap = self.bootstraps.get(rid)
        require(bootstrap and bootstrap.lobby == lobby["id"] and bootstrap.room.hex() == room, "bootstrap generation unavailable")
        allocation = self.allocations.get(lobby["id"])
        require(allocation and allocation.epoch == match_id(epoch) and allocation.active and
                any(member[0] == bootstrap.client_id and member[2] == rid for member in allocation.members), "frozen migration binding mismatch")
        if bootstrap.stage == "closed":
            return {"closed": True}
        require(bootstrap.stage == "admitted_lobby" and self.directory.all_bound(allocation.room), "frozen relay paths are not ready")
        self.directory.close(bootstrap.room)
        bootstrap.stage, bootstrap.expires = "closed", now + 120
        return {"closed": True}
