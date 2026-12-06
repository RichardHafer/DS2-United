"""Reference client for the United directory API and integration tests."""
import json
import base64
import hmac
from urllib.parse import urlsplit
from urllib.request import Request, HTTPRedirectHandler, build_opener


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


class Client:
    def __init__(self, base_url):
        parsed = urlsplit(base_url)
        if parsed.scheme != "https" and not (parsed.scheme == "http" and parsed.hostname in ("localhost", "127.0.0.1", "::1")):
            raise ValueError("HTTPS required outside loopback")
        if parsed.username or parsed.password or parsed.query or parsed.fragment:
            raise ValueError("invalid service URL")
        self.base_url, self.token = base_url.rstrip("/"), ""
        self.opener = build_opener(NoRedirect())

    def request(self, route, **data):
        if not route.startswith("/v1/") or "?" in route or "#" in route:
            raise ValueError("invalid route")
        request = Request(self.base_url + route, json.dumps(data).encode(),
                          {"Content-Type": "application/json", "Authorization": "Bearer " + self.token}, method="POST")
        with self.opener.open(request, timeout=5) as response:
            raw = response.read(1024 * 1024 + 1)
            if len(raw) > 1024 * 1024:
                raise ValueError("response too large")
            return json.loads(raw)

    def connect(self):
        self.token = self.request("/v1/session")["token"]
        return self

    @staticmethod
    def proof(key, payload):
        raw = base64.urlsafe_b64decode(key + "=" * (-len(key) % 4))
        if len(raw) != 32:
            raise ValueError("invalid proof key")
        return base64.urlsafe_b64encode(hmac.digest(raw, payload.encode("ascii"), "sha256")).rstrip(b"=").decode()
