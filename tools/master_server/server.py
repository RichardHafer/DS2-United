"""United directory and admission service. No game traffic or Blaze dependency."""
from __future__ import annotations

import argparse
import base64
import hashlib
import hmac
import ipaddress
import json
import secrets
import ssl
import threading
import time
from collections import defaultdict, deque
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlsplit

if __package__:
    from .relay_control import RelayRejected
else:
    if __name__ == "__main__":
        import sys
        from pathlib import Path
        sys.path.insert(0, str(Path(__file__).resolve().parent))
    from relay_control import RelayRejected


class Rejected(Exception):
    def __init__(self, status, reason):
        self.status, self.reason = status, reason


def require(condition, reason, status=400):
    if not condition:
        raise Rejected(status, reason)


def text(value, field, limit=96):
    require(isinstance(value, str) and 0 < len(value) <= limit
            and all(32 <= ord(c) < 127 for c in value), f"invalid {field}")
    return value


def number(value, field, low, high):
    require(type(value) is int and low <= value <= high, f"invalid {field}")
    return value


def compatibility(data):
    require(isinstance(data, dict), "invalid compatibility")
    return {k: text(data.get(k), k) for k in ("protocol", "build", "content", "rules")}


def password_digest(password, salt):
    return hashlib.pbkdf2_hmac("sha256", password.encode(), salt, 120000)


def encode(value):
    return base64.urlsafe_b64encode(value).rstrip(b"=").decode()


def lan_address(value):
    text(value, "LAN address", 15)
    try:
        address = ipaddress.IPv4Address(value)
    except ipaddress.AddressValueError:
        raise Rejected(400, "invalid LAN address") from None
    require(any(address in ipaddress.IPv4Network(network) for network in
                ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16")), "LAN address must be RFC1918")
    return str(address)


class Directory:
    LOBBY_TTL = 45
    SESSION_TTL = 3600
    TICKET_TTL = 20
    MAX_LOBBIES = 1024
    MAX_SESSIONS = 8192
    IP_REQUESTS_PER_MINUTE = 256
    SESSION_REQUESTS_PER_MINUTE = 120

    def __init__(self, clock=time.monotonic, relay_control=None):
        self.clock = clock
        self.key = secrets.token_bytes(32)
        self.lock = threading.RLock()
        self.sessions, self.lobbies, self.reservations, self.redeemed = {}, {}, {}, {}
        self.requests = defaultdict(deque)
        self.session_requests = defaultdict(deque)
        self.relay_control = relay_control

    def sweep(self, now):
        for token, session in list(self.sessions.items()):
            if session["expires"] <= now:
                del self.sessions[token]
                self.session_requests.pop(token, None)
        for lid, lobby in list(self.lobbies.items()):
            if lobby["expires"] <= now or lobby["owner"] not in self.sessions:
                del self.lobbies[lid]
        for rid, reservation in list(self.reservations.items()):
            if reservation["expires"] <= now or reservation["lobby"] not in self.lobbies:
                del self.reservations[rid]
        for rid, record in list(self.redeemed.items()):
            if record["expires"] <= now or record["lobby"] not in self.lobbies:
                del self.redeemed[rid]
        for ip, history in list(self.requests.items()):
            while history and history[0] <= now - 60:
                history.popleft()
            if not history:
                del self.requests[ip]
        for token, history in list(self.session_requests.items()):
            while history and history[0] <= now - 60:
                history.popleft()
            if not history:
                del self.session_requests[token]
        if self.relay_control:
            self.relay_control.sweep(self.lobbies, {session["id"] for session in self.sessions.values()}, now, self.reservations)

    def relay_call(self, operation, *args):
        require(self.relay_control is not None, "relay control disabled", 404)
        try:
            return getattr(self.relay_control, operation)(*args)
        except RelayRejected as error:
            raise Rejected(error.status, error.reason) from None

    def session(self, token):
        require(token in self.sessions, "invalid or expired session", 401)
        return self.sessions[token]

    def owned(self, lid, token):
        self.session(token)
        lobby = self.lobbies.get(lid)
        require(lobby is not None, "lobby unavailable", 404)
        require(hmac.compare_digest(lobby["owner"], token), "not lobby owner", 403)
        return lobby

    def reserved(self, lid):
        return sum(r["seats"] for r in self.reservations.values() if r["lobby"] == lid)

    def public(self, lobby):
        return {k: lobby[k] for k in ("id", "name", "map", "region", "capacity", "players", "bots", "phase", "compat")} | {
            "transport_verified": False,
            "relay_required": lobby.get("relay_required", False),
            "available": max(0, lobby["capacity"] - lobby["players"] - lobby["bots"] - self.reserved(lobby["id"]))}

    def issue(self, lobby, token, seats, now):
        require(lobby["phase"] == "waiting", "match already started", 409)
        require(self.session(token)["id"] not in lobby["members"], "already admitted", 409)
        require(self.public(lobby)["available"] >= seats, "lobby full", 409)
        require(not any(r["client"] == token for r in self.reservations.values()), "already reserved", 409)
        rid = secrets.token_urlsafe(24)
        # The opaque payload contains no session credential or endpoint.
        payload = encode(json.dumps({"v": 1, "id": rid, "lobby": lobby["id"]}, separators=(",", ":")).encode())
        ticket = payload + "." + encode(hmac.digest(self.key, payload.encode(), "sha256"))
        self.reservations[rid] = {"lobby": lobby["id"], "client": token, "seats": seats,
                                  "expires": now + self.TICKET_TTL, "ticket": ticket, "proof_key": secrets.token_bytes(32)}
        result = {"ticket": ticket, "expires_in": self.TICKET_TTL, "reservation": rid,
                "proof_key": encode(self.reservations[rid]["proof_key"]),
                "lobby": self.public(lobby), "endpoint": lobby["endpoint"]}
        if lobby.get("lan_endpoint") and self.session(token)["ip"] == lobby["endpoint"]["ip"]:
            result["lan_endpoint"] = lobby["lan_endpoint"]
        return result

    def dispatch(self, route, data, token="", ip="127.0.0.1"):
        require(isinstance(data, dict), "JSON object required")
        # No proxy headers are trusted. A deployment proxy must preserve source identity deliberately.
        ipaddress.ip_address(ip)
        with self.lock:
            now = self.clock()
            self.sweep(now)
            require(len(self.requests) < 16384 or ip in self.requests, "service busy", 503)
            history = self.requests[ip]
            require(len(history) < self.IP_REQUESTS_PER_MINUTE, "source rate limit", 429)
            history.append(now)
            if route == "/v1/session":
                require(len(self.sessions) < self.MAX_SESSIONS, "service full", 503)
                require(sum(s["ip"] == ip for s in self.sessions.values()) < 16, "session limit", 429)
                secret = secrets.token_urlsafe(32)
                self.sessions[secret] = {"id": secrets.token_urlsafe(16), "ip": ip, "expires": now + self.SESSION_TTL}
                return {"token": secret, "expires_in": self.SESSION_TTL}
            session = self.session(token)
            require(session["ip"] == ip, "session source changed", 401)
            session_history = self.session_requests[token]
            require(len(session_history) < self.SESSION_REQUESTS_PER_MINUTE, "session rate limit", 429)
            session_history.append(now)
            session["expires"] = now + self.SESSION_TTL
            if route.startswith("/v1/relay/"):
                self.relay_call("available")
                lid = text(data.get("lobby"), "lobby")
                if route in ("/v1/relay/bootstrap-list", "/v1/relay/bootstrap-close"):
                    lobby = self.owned(lid, token)
                    if route.endswith("bootstrap-list"):
                        return self.relay_call("bootstrap_list", lobby, now)
                    return self.relay_call("bootstrap_close", lobby, text(data.get("reservation"), "reservation"),
                                           data.get("room"), data.get("match_id"), now)
                if route == "/v1/relay/bootstrap":
                    lobby = self.lobbies.get(lid)
                    require(lobby is not None, "lobby unavailable", 404)
                    rid = text(data.get("reservation"), "reservation")
                    reservation = self.reservations.get(rid)
                    bootstrap = self.relay_control.bootstraps.get(rid)
                    require((reservation and reservation["lobby"] == lid) or (bootstrap and bootstrap.lobby == lid), "reservation unavailable", 409)
                    if reservation:
                        require(reservation["client"] in self.sessions, "reservation session expired", 409)
                        client_id = self.sessions[reservation["client"]]["id"]
                    else:
                        client_id = bootstrap.client_id
                    return self.relay_call("bootstrap", lobby, reservation, rid, self.sessions[lobby["owner"]]["id"], client_id, session["id"], now)
                if route in ("/v1/relay/provision", "/v1/relay/close"):
                    lobby = self.owned(lid, token)
                    if route.endswith("close"):
                        return self.relay_call("close", lobby, data.get("match_id"))
                    live_ids = {current["id"] for current in self.sessions.values()}
                    require(set(lobby["members"]).issubset(live_ids), "admitted session expired", 409)
                    return self.relay_call("provision", lobby, session["id"], data.get("match_id"), data.get("members"), now)
                if route == "/v1/relay/credential":
                    lobby = self.lobbies.get(lid)
                    require(lobby is not None, "lobby unavailable", 404)
                    return self.relay_call("credential", lobby, session["id"], data.get("match_id"), now)
                raise Rejected(404, "unknown relay route")
            if route == "/v1/lobbies/create":
                require(len(self.lobbies) < self.MAX_LOBBIES, "directory full", 503)
                require(not any(l["owner"] == token for l in self.lobbies.values()), "already hosting", 409)
                compat = compatibility(data.get("compat"))
                capacity = number(data.get("capacity"), "capacity", 2, 8)
                bots = number(data.get("bots", 0), "bots", 0, 7)
                require(1 + bots <= capacity, "invalid slot allocation")
                port = number(data.get("port"), "port", 1024, 63535)
                lan = lan_address(data["lan_ip"]) if "lan_ip" in data else None
                private = data.get("private", False)
                require(type(private) is bool, "invalid private")
                relay_required = data.get("relay_required", False)
                require(type(relay_required) is bool, "invalid relay_required")
                if relay_required:
                    self.relay_call("available")
                password = data.get("password", "")
                require(isinstance(password, str) and len(password) <= 128, "invalid password")
                phase = data.get("phase", "checking")
                require(phase in ("checking", "waiting"), "invalid initial phase")
                lid, salt = secrets.token_urlsafe(16), secrets.token_bytes(16)
                lobby = {"id": lid, "owner": token, "name": text(data.get("name"), "name", 48),
                         "map": text(data.get("map"), "map", 64), "region": text(data.get("region"), "region", 24),
                         "capacity": capacity, "players": 1, "bots": bots, "phase": phase, "compat": compat,
                         "private": private or bool(password), "relay_required": relay_required,
                         "code": secrets.token_urlsafe(12), "salt": salt,
                         "password": password_digest(password, salt) if password else None,
                         "endpoint": {"ip": ip, "game_port": port, "data_port": port + 1000, "lobby_port": port + 2000},
                         "members": {}, "member_reservations": {}, "member_machines": {}, "expires": now + self.LOBBY_TTL}
                if lan:
                    lobby["lan_endpoint"] = lobby["endpoint"] | {"ip": lan}
                self.lobbies[lid] = lobby
                return {"lobby": self.public(lobby), "join_code": lobby["code"], "heartbeat_seconds": 10}
            if route == "/v1/lobbies/list":
                compat = compatibility(data.get("compat"))
                cursor = data.get("cursor", "")
                require(isinstance(cursor, str) and len(cursor) <= 96, "invalid cursor")
                matching = sorted((l for l in self.lobbies.values() if not l["private"] and l["compat"] == compat and l["id"] > cursor), key=lambda l: l["id"])
                page = matching[:128]
                return {"lobbies": [self.public(l) for l in page], "next_cursor": page[-1]["id"] if len(matching) > len(page) else ""}
            if route in ("/v1/lobbies/heartbeat", "/v1/lobbies/close", "/v1/admission/challenge", "/v1/admission/redeem", "/v1/admission/abort"):
                lobby = self.owned(text(data.get("lobby"), "lobby"), token)
                if route.endswith("close"):
                    del self.lobbies[lobby["id"]]
                    self.sweep(now)
                    return {"closed": True}
                if route.endswith("heartbeat"):
                    phase = data.get("phase", lobby["phase"])
                    require(phase in ("checking", "waiting", "loading", "playing", "results"), "invalid phase")
                    # Admissions count as occupied immediately; only explicit departure reduces it.
                    departed = data.get("departed", [])
                    require(isinstance(departed, list) and len(departed) <= 7, "invalid departed members")
                    for client_id in departed:
                        text(client_id, "client_id")
                    if self.relay_control:
                        self.relay_call("check_phase", lobby, phase)
                    for client_id in departed:
                        lobby["players"] -= lobby["members"].pop(client_id, 0)
                        lobby["member_reservations"].pop(client_id, None)
                        lobby["member_machines"].pop(client_id, None)
                    lobby["phase"], lobby["expires"] = phase, now + self.LOBBY_TTL
                    if self.relay_control:
                        self.relay_call("heartbeat", lobby, now)
                    result = {"lobby": self.public(lobby)}
                    if self.relay_control and self.relay_control.enabled:
                        result["relay_status"] = self.relay_call("status", lobby["id"], now)
                    return result
                ticket = text(data.get("ticket"), "ticket", 512)
                try:
                    payload, signature = ticket.split(".")
                    expected = encode(hmac.digest(self.key, payload.encode(), "sha256"))
                    require(hmac.compare_digest(expected, signature), "invalid ticket", 403)
                    claims = json.loads(base64.urlsafe_b64decode(payload + "=" * (-len(payload) % 4)))
                    require(claims["v"] == 1 and claims["lobby"] == lobby["id"], "wrong ticket audience", 403)
                    reservation = self.reservations.get(claims["id"])
                except (ValueError, KeyError, TypeError):
                    raise Rejected(403, "invalid ticket") from None
                accepted = self.redeemed.get(claims["id"])
                if route.endswith("abort"):
                    if reservation:
                        del self.reservations[claims["id"]]
                    # The membership generation outlives the short redemption reply cache.
                    client_id = next((cid for cid, rid in lobby["member_reservations"].items() if rid == claims["id"]), None)
                    if client_id:
                        lobby["players"] -= lobby["members"].pop(client_id, 0)
                        lobby["member_reservations"].pop(client_id, None)
                        lobby["member_machines"].pop(client_id, None)
                    if accepted:
                        accepted["aborted"] = True
                    self.sweep(now)
                    return {"aborted": True}
                if accepted and route.endswith("redeem"):
                    require(not accepted.get("aborted"), "admission aborted", 409)
                    require(lobby["member_reservations"].get(accepted["result"]["client_id"]) == claims["id"], "admission ended", 409)
                    require(all(data.get(key) == accepted[key] for key in ("ticket", "endpoint", "machine", "challenge", "proof")), "redemption binding mismatch", 403)
                    require(all(data.get(key) == accepted.get(key) for key in ("relay_room", "relay_peer")) and
                            (accepted.get("relay_room") is None or type(data.get("relay_peer")) is int), "redemption route mismatch", 403)
                    return accepted["result"]
                require(reservation is not None and hmac.compare_digest(reservation["ticket"], ticket), "ticket expired or consumed", 409)
                require(lobby["phase"] == "waiting", "match already started", 409)
                endpoint = text(data.get("endpoint"), "endpoint", 64)
                machine = number(data.get("machine"), "machine", 1, 7)
                if self.relay_control:
                    route_claims = self.relay_call("admission_route", lobby, reservation, claims["id"], data)
                else:
                    require("relay_room" not in data and "relay_peer" not in data, "relay control disabled", 403)
                    route_claims = {}
                if route.endswith("challenge"):
                    challenge = reservation.get("challenge")
                    if challenge:
                        require(challenge["endpoint"] == endpoint and challenge["machine"] == machine, "challenge already bound", 409)
                    else:
                        challenge = {"id": secrets.token_urlsafe(24), "lobby": lobby["id"], "reservation": claims["id"], "endpoint": endpoint, "machine": machine} | route_claims
                        challenge["payload"] = encode(json.dumps(challenge, sort_keys=True, separators=(",", ":")).encode())
                        reservation["challenge"] = challenge
                    return {"challenge": challenge["id"], "payload": challenge["payload"], "expires_in": max(1, int(reservation["expires"] - now))}
                challenge = reservation.get("challenge")
                require(challenge is not None, "challenge required", 403)
                require(challenge["endpoint"] == endpoint and challenge["machine"] == machine
                        and challenge["id"] == data.get("challenge"), "challenge mismatch", 403)
                proof = text(data.get("proof"), "proof", 64)
                expected_proof = encode(hmac.digest(reservation["proof_key"], challenge["payload"].encode(), "sha256"))
                require(hmac.compare_digest(proof, expected_proof), "invalid proof", 403)
                client = self.session(reservation["client"])
                require(client["id"] not in lobby["members"], "already admitted", 409)
                require(machine not in lobby["member_machines"].values(), "machine already admitted", 409)
                require(len(self.redeemed) < 16384, "admission cache full", 503)
                if self.relay_control:
                    self.relay_call("admitted", lobby, reservation, claims["id"], now)
                lobby["players"] += reservation["seats"]
                lobby["members"][client["id"]] = reservation["seats"]
                lobby["member_reservations"][client["id"]] = claims["id"]
                lobby["member_machines"][client["id"]] = machine
                result = {"admitted": True, "client_id": client["id"], "seats": reservation["seats"]}
                self.redeemed[claims["id"]] = {key: data[key] for key in ("ticket", "endpoint", "machine", "challenge", "proof")}
                self.redeemed[claims["id"]].update({key: data.get(key) for key in ("relay_room", "relay_peer")})
                self.redeemed[claims["id"]].update({"lobby": lobby["id"], "expires": now + 120, "result": result})
                del self.reservations[claims["id"]]
                return result
            if route in ("/v1/admission/reserve", "/v1/quickplay"):
                compat = compatibility(data.get("compat"))
                seats = number(data.get("seats", 1), "seats", 1, 7)
                if route.endswith("reserve"):
                    lid, code = data.get("lobby"), data.get("join_code")
                    if code:
                        text(code, "join_code")
                    else:
                        text(lid, "lobby")
                    lobby = next((l for l in self.lobbies.values() if l["code"] == code), None) if code else self.lobbies.get(lid)
                    require(lobby is not None, "lobby unavailable", 404)
                    require(not lobby["private"] or (isinstance(code, str) and hmac.compare_digest(code, lobby["code"])), "lobby unavailable", 404)
                    require(lobby["owner"] != token, "cannot join own lobby", 409)
                    require(lobby["compat"] == compat, "incompatible build, content or rules", 409)
                    password = data.get("password", "")
                    require(isinstance(password, str) and len(password) <= 128, "invalid password")
                    require(lobby["password"] is None or hmac.compare_digest(lobby["password"], password_digest(password, lobby["salt"])), "incorrect password", 403)
                else:
                    region = text(data.get("region"), "region", 24)
                    candidates = [l for l in self.lobbies.values() if not l["private"] and l["phase"] == "waiting"
                                  and l["compat"] == compat and l["owner"] != token and self.public(l)["available"] >= seats]
                    require(candidates, "no compatible lobby", 404)
                    lobby = min(candidates, key=lambda l: (l["region"] != region, self.public(l)["available"], l["id"]))
                return self.issue(lobby, token, seats, now)
            if route == "/v1/admission/cancel":
                rid = text(data.get("reservation"), "reservation")
                reservation = self.reservations.get(rid)
                accepted = self.redeemed.get(rid)
                require(not reservation or reservation["client"] == token, "not reservation owner", 403)
                require(not accepted or accepted["result"]["client_id"] == session["id"], "not admission owner", 403)
                membership = next(((lobby, client_id) for lobby in self.lobbies.values()
                                   for client_id, generation in lobby["member_reservations"].items() if generation == rid), None)
                require(not membership or membership[1] == session["id"], "not admission owner", 403)
                if reservation:
                    del self.reservations[rid]
                if membership:
                    lobby, client_id = membership
                    lobby["players"] -= lobby["members"].pop(client_id, 0)
                    lobby["member_reservations"].pop(client_id, None)
                    lobby["member_machines"].pop(client_id, None)
                if accepted:
                    accepted["aborted"] = True
                self.sweep(now)
                return {"cancelled": True}
            raise Rejected(404, "unknown route")


class Handler(BaseHTTPRequestHandler):
    server_version = "UnitedDirectory/1"

    def setup(self):
        super().setup()
        self.connection.settimeout(5)

    def do_POST(self):
        try:
            route = urlsplit(self.path).path
            require(ipaddress.ip_address(self.client_address[0]).is_loopback or isinstance(self.connection, ssl.SSLSocket),
                    "API credentials require TLS outside loopback", 403)
            require(self.headers.get("Content-Type") == "application/json", "application/json required", 415)
            require(not self.headers.get("Transfer-Encoding"), "transfer encoding unsupported")
            size = int(self.headers.get("Content-Length", "0"))
            require(0 < size <= 8192, "invalid body size", 413)
            data = json.loads(self.rfile.read(size))
            auth = self.headers.get("Authorization", "")
            token = auth[7:] if auth.startswith("Bearer ") else ""
            result = self.server.directory.dispatch(route, data, token, self.client_address[0])
            status = 200
        except Rejected as error:
            status, result = error.status, {"error": error.reason}
        except (ValueError, UnicodeError, TimeoutError):
            status, result = 400, {"error": "invalid request"}
        body = json.dumps(result, separators=(",", ":")).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format, *args):
        pass  # Never log credentials, tickets or request bodies.


class Server(ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, address, directory=None):
        self.directory = directory or Directory()
        self.workers = threading.BoundedSemaphore(32)
        super().__init__(address, Handler)

    def process_request(self, request, client_address):
        if not self.workers.acquire(blocking=False):
            self.shutdown_request(request)
            return
        try:
            super().process_request(request, client_address)
        except Exception:
            self.workers.release()
            raise

    def process_request_thread(self, request, client_address):
        try:
            super().process_request_thread(request, client_address)
        finally:
            self.workers.release()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bind", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8765)
    args = parser.parse_args()
    # Public deployments need a TLS reverse proxy and bounded connection handling.
    with Server((args.bind, args.port)) as server:
        print(f"United directory listening on {args.bind}:{server.server_port}")
        server.serve_forever()
