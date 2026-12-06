# United master server

This service supplies a Blaze-free lobby directory, compatible lobby selection and admission tickets. It is an offline-tested backend foundation, not a deployed service or an integrated in-game browser. The Python reference client and native WinHTTP worker exercise the same API. No UI layout is prescribed.

Run the local tests from the United repository:

```powershell
python -I -m unittest discover -s tools/master_server -p test*.py -v
```

Build native tests first with `scripts/build_master_tests.cmd` and `scripts/build_master_relay_tests.cmd`. The Python suite then also runs the x86 worker through create, list, Quick Play, challenge, HMAC proof, redemption and close against an ephemeral loopback HTTP server. The real challenge and proof envelopes cross loopback UDP sockets. That server stops at test completion. A second native executable includes the actual runtime admission adapter with game/HTTP boundary stubs, checking source restrictions, machine assignment, lost-reply reconciliation, launch protection, abort cleanup, timeout and LAN fallback. The combined native master/relay test accepts an explicit executable path through `python -I tools/master_server/test_native_relay.py <path-to-coop_master_relay_tests.exe>`.

Start a development instance manually:

```powershell
python -I tools/master_server/server.py --bind 127.0.0.1 --port 8765
```

The service remains bound to loopback by default. All state and the ticket signing key are ephemeral: a restart invalidates sessions, listings and tickets. No credentials or ticket bodies are logged.

Optional [relay control](RELAY_CONTROL.md) connects this directory to the UDP relay before and after admission. It is disabled by default and requires explicit construction of the co-located adapter. There is no CLI switch that enables it implicitly. Reservation-bound lobby bootstrap preserves ticket/challenge/proof admission, then a separate frozen allocation supplies all three match channels. Combined tests exercise real HTTP and UDP without a direct host/client path. Runtime integration and Internet/game validation remain separate checkpoints.

## API contract

Every request is a POST with Content-Type application/json and a JSON object. Except session creation, requests use Authorization: Bearer followed by the session token. Error responses contain an error string and an appropriate HTTP status. Requests are limited to 8192 bytes, 120 authenticated requests per session per minute, and 256 total requests per source IP per minute. The shared source budget accommodates eight players behind one NAT; each session retains its own limit. At most 32 HTTP handlers run concurrently, with five-second socket timeouts.

The entire HTTP API requires an actual TLS socket outside loopback, including session creation, passwords and admission credentials. Plain HTTP from a remote source is rejected before request-body processing. Forwarded scheme headers do not bypass this check. Direct in-process Directory calls are a trusted test/control boundary.

Compatibility is an exact four-field object: protocol, build, content and rules. Values are bounded ASCII strings. The native integration must compute canonical content and effective rules hashes, rather than trust editable display names. Matching only by release version is insufficient.

| Route | Request | Result |
| --- | --- | --- |
| /v1/session | Empty object | Random bearer token and 3600-second idle lifetime |
| /v1/lobbies/create | name, map, region, capacity (2..8), port, compat; optional bots, private, password, phase, lan_ip, relay_required | Lobby, private join code, heartbeat interval; service default phase checking |
| /v1/lobbies/heartbeat | lobby; optional phase and departed list of admitted client IDs | Updated lobby; expiry refreshed to 45 seconds |
| /v1/lobbies/close | lobby | Removes the owner's listing and reservations |
| /v1/lobbies/list | compat; optional cursor | At most 128 compatible public listings and next_cursor; no IP addresses or credentials |
| /v1/admission/reserve | lobby or join_code, compat; optional seats (1..7), password | Ticket, reservation ID, secret proof_key, 20-second lifetime, host endpoint; optional same-LAN endpoint |
| /v1/quickplay | compat, region; optional seats | Same reservation result; chooses a waiting public lobby, preferring region and fuller compatible lobbies |
| /v1/admission/cancel | reservation | Cancels only the caller's reservation |
| /v1/admission/challenge | lobby, ticket, endpoint, machine; host credential | Challenge ID and opaque base64url payload bound to lobby, reservation, observed UDP endpoint and assigned machine |
| /v1/admission/redeem | lobby, ticket, endpoint, machine, challenge, proof; host credential | Verifies proof, consumes the ticket once and returns admitted client_id and seats; identical retries recover that result |
| /v1/admission/abort | lobby, ticket; host credential | Cancels a pending reservation or releases the exact admitted reservation generation |
| /v1/relay/bootstrap | lobby, reservation; host or exact reserved client credential | Own secret for a reservation-bound lobby-only pair route; remains lobby-only after admission |
| /v1/relay/bootstrap-list | lobby; host credential | At most seven active pair-route IDs, stages and remaining lifetimes; no secrets |
| /v1/relay/bootstrap-close | lobby, reservation, room, match_id; host credential | Closes the exact pair after all frozen relay endpoints validate; exact retry is idempotent |
| /v1/relay/provision | lobby, match_id, exact admitted members list; host credential | Optional frozen relay allocation, loading phase and only the host's own relay credential |
| /v1/relay/credential | lobby, match_id; admitted participant credential | Only that frozen participant's relay secret, grants, roster and remaining lease |
| /v1/relay/close | lobby, match_id; host credential | Withdraws that exact match allocation; repeated close is harmless |

The host heartbeat runs every ten seconds. Phases are checking, waiting, loading, playing and results. Waiting means admission is open, not that Internet gameplay has been proven. Every listing explicitly reports `transport_verified:false`; the service does not attest UDP/TNL reachability. New admission only succeeds while waiting. A phase change prevents new redemption of an earlier ticket; identical retries can still recover an already committed admission. Private or password-protected lobbies never appear in public listings or Quick Play. Passwords are salted with PBKDF2; clients must also possess the private join code.

Reservations consume capacity atomically, including bot slots. Redemption converts reserved seats to occupied seats atomically. A departure names the admitted client ID, making repeated departure reports harmless. A party reserves seats as one admission; the game integration must securely associate each party member before it advertises party support.

Optional relay admission adds `relay_room` and integer `relay_peer:1` to Challenge and Redeem, using `relay/<room>/1` for the bound endpoint. These fields enter the signed challenge and cached redemption binding. The bootstrap room permits only lobby traffic and does not bypass proof verification. Its pending lease expires with the reservation; after admission only host heartbeat renews it. See [the complete bootstrap contract](RELAY_CONTROL.md#reservation-bootstrap-and-lobby-continuity).

`relay_required` is a strict creation-time boolean, default false. True requires the operator's enabled relay adapter. Listings, host responses and reservation responses expose this immutable choice so joining clients select the same route. A required-relay lobby rejects Challenge and Redeem without the reservation's established bootstrap binding; changing a heartbeat field cannot downgrade it. Direct lobbies retain their existing admission path and may still opt into bootstrap individually.

## Native client integration

`src/coop_master_client.h` implements a bounded worker, with 32 queued requests/results, HTTPS outside loopback, redirects/cookies disabled, two-second WinHTTP stage timeouts, a ten-second response deadline and a 256 KiB response bound. `coop_master_protocol.h` validates bounded ASCII JSON, response fields and endpoint ports. It rejects duplicate JSON keys, excessive nesting, integer overflow and malformed structures. No HTTP runs in a render or simulation hook.

`runtime_coop_master.inc` supplies Install/Tick, result polling and explicit hosting/join/admission APIs. It reads `[MasterServer] Enabled=0`, `Url=` and optional `LanAddress=`. When enabled it pins the ASI and keeps a heap-owned worker for process lifetime, avoiding thread joins under the loader lock. Hot-unloading an enabled ASI is not supported. The standalone worker's Stop must run outside DllMain and game/render hooks. No UI actions or automatic public hosting are installed by this adapter. A bound lobby socket and passed static readiness check permit waiting; lobby launch changes the directory phase to loading, the Versus loading barrier permits playing, and result preparation reports results. Closing the lobby or completing teardown withdraws its listing. The existing session and environment-launcher paths cannot be converted into protected sessions implicitly.

Host validates the known map, total capacity and the actual enabled bot count before opening a fresh lobby, configures the native host role and selects Versus explicitly. It pins the advertised map, mode, bots and capacity until close. `master::LaunchMatches` participates in the existing readiness/final-launch path, so changing the picker or runtime bot allocation cannot launch a different contract. Protected clients reject a Launch packet for another map or mode before configuring native peers. Runtime party reservations remain disabled until individual peers can be bound securely.

The adapter derives protocol from the Versus wire version, build from the plugin timestamp, content from the generated expected pool manifest, and rules from the shared configuration fingerprint excluding MasterServer settings. The content field describes expected assets, not an independent hash of the installed bytes; runtime readiness must validate required assets before use. These are compatibility fingerprints, not anti-cheat guarantees.

1. Establish an anonymous service session, retaining the bearer in memory.
2. Host a listing only after the Versus readiness check passes and the lobby socket is bound. Report actual slots and compatible content/rules. Waiting permits admission attempts; callers remain responsible for reachable ports. Gameplay remains gated separately by the native loading barrier.
3. Join or Quick Play obtains a short-lived ticket, a secret proof_key and the host endpoint through HTTPS. Share only the ticket through a new versioned admission message. Never send proof_key over UDP. Do not expand an existing fixed-size lobby packet silently.
4. The host asks the service for a challenge bound to the ticket, observed UDP source endpoint and assigned machine. It forwards challenge ID and payload to that endpoint. The client verifies the packet came from its reserved host and matches its pending lobby/reservation. `coop_master::MakeProof` validates the payload's typed lobby/reservation/challenge/endpoint/machine fields and computes HMAC-SHA256 of the opaque payload string with the decoded proof_key. The host sends this proof to redeem. The service validates before consuming; a ticket alone cannot be redeemed. Repeat challenge requests with identical bindings return the same challenge, while rebinding is refused. The host must accept redemption only for the same pending endpoint, machine and reservation and then bind client_id to that connection. A legacy raw-ticket fallback is not supported.
5. A successful directory admission reserves game capacity but does not prove that TNL or the side channel connects. If connectivity fails, report that admission's departure and release its game slot.
6. On host exit close the listing; when the host disappears, expiry removes it automatically. The current adapter withdraws the listing after returning to idle; a fresh protected lobby requires a fully reusable runtime without a retained session.

Redemption results are cached for 120 seconds and bound to the exact host, ticket, challenge, endpoint, machine and proof. A lost HTTP reply can therefore be retried without consuming a second seat. The runtime keeps uncertain requests, retries within the admission window and then requests Abort. Abort cannot remove a newer admission by the same client. If reconciliation still has not completed 60 seconds after the attempt began, the runtime withdraws the listing and stops renewing it; the server's 45-second lobby expiry bounds residual capacity. The runtime currently admits one seat per connection; API party reservations are not exposed by game admission.

`runtime_coop_master_admission.inc` gates lobby Hello/Welcome with a separate bounded U2MA protocol, retains source endpoint and machine bindings, and requires successful HTTPS redemption before the lobby admits the member. Raw-ticket-only fallback is absent. Client challenges are accepted only from the selected reserved host endpoint and only for the pending typed claims. The expected lobby receive buffer is 1200 bytes; envelopes are at most 1008 bytes. Secret proof keys never enter UDP or diagnostics. Internal results continue draining even if caller-visible result history reaches its 32-entry limit.

`runtime_coop_master_relay.inc` owns native relay control lifetime. Eight process-lifetime workers start during enabled master initialization; `[MasterServer] Relay=0` is the host preference, while joining clients follow `relay_required` from their reservation. Host preference does not silently downgrade if initialization fails. Bootstrap grants pin the source port from an authenticated relay-carried Hello and retain logical endpoints across frozen provisioning. The coordinator uses absolute credential deadlines, bounded asynchronous retries and a 25-second migration deadline until validated frozen paths are selected. Worker failures remain fail-closed; only explicit lobby cancellation or completed teardown resets routing. The production-include harness is built with `scripts/build_master_relay_runtime_tests.cmd` and does not start the game.

The public endpoint is derived from the observed HTTP source address and the validated host game port. Data and lobby ports are game port +1000 and +2000. The optional host `LanAddress` must be a canonical RFC1918 IPv4 address. The service discloses that candidate only to a reserved client with the same observed public IP, never through browsing. Sessions are bound to their observed source IP. The native client validates candidate addressing and port consistency, attempts LAN first and tries the public endpoint once after three seconds without a valid proof challenge. It never switches after signing a challenge. If a host challenge bound the earlier source but its UDP reply was lost, fallback can fail closed and requires a fresh reservation. There is no automatic adapter selection; a configured LAN address must be the host's reachable local address.

Address exchange is not a reachability test. Public ping, NAT mapping and general hole punching remain absent. Quick Play ranks region and occupancy, not measured latency. Direct sessions require working direct/VPN connectivity or port setup; optional relay is separately provisioned and requires native routing integration for every channel. The runtime's full-mesh loading barrier must establish the data and native TNL channels before gameplay. These tests do not establish Internet or in-game readiness.

## Deployment requirements

Do not expose the development HTTP listener directly. Remote plain HTTP is refused; a deployment needs TLS termination that satisfies the handler's actual transport check, request/connection bounds at the edge, health monitoring and a deliberate source-address policy. The service deliberately ignores forwarded-IP and forwarded-scheme headers; a proxy that hides every client behind one address will also collapse rate limits and host endpoints. Correct source propagation must be authenticated and explicitly implemented before proxy deployment. Never trust arbitrary X-Forwarded-For or X-Forwarded-Proto from public callers.

Anonymous sessions and HMAC tickets protect this API's ownership and one-time reservation flow; they do not prove account identity, gameplay honesty or competitive rank. A public release additionally needs connection-bound admission, moderation, persistent operator configuration, operational abuse testing and a transport solution for non-direct peers. No Vandal infrastructure is contacted and no Steamworks or Blaze service is used.
