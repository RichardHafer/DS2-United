# Optional relay control integration

The master directory provisions the UDP relay through a co-located adapter. The feature is disabled by default and no public service is deployed. The tested paths include reservation-bound lobby bootstrap, proof admission carried exclusively over relay, frozen relay provisioning, per-participant credential retrieval, three real UDP peers, result-phase restrictions and explicit closure. Native integration is a separate consumer of this contract.

Run the complete offline checks:

```powershell
python -I -m unittest discover -s tools/master_server -p test*.py -v
python -I -m unittest discover -s tools/transport_relay -p test_transport.py -v
```

The master checks cover the directory, frozen control and bootstrap, including real HTTP/UDP tests. Native executable integration tests run when their compiled artifacts are available. The second command runs the 15 isolated transport tests. The three-peer test delivers all 18 directed Game/Data/Lobby paths and closes every listener and socket afterward. A CLI regression launches the documented isolated Python entry point on an ephemeral loopback port, requests a session and terminates that child. No game, router or external endpoint is involved.

## Explicit construction

`Directory()` has no relay. `RelayControl(..., enabled=False)` remains disabled even when constructed. An authorized host cannot enable the operator's relay feature by sending a JSON field. Trusted application setup must opt in explicitly:

```python
from tools.master_server.server import Directory as MasterDirectory
from tools.master_server.relay_control import RelayControl
from tools.transport_relay.relay import Directory as RelayDirectory

registry = RelayDirectory()
control = RelayControl(registry, ("127.0.0.1", 41000), enabled=True)
master = MasterDirectory(relay_control=control)
```

This constructs objects only. A listener must be created separately; its actual endpoint must match the configured address. Tests bind ephemeral loopback ports and inject that real address. The registry and master should share the same monotonic clock source. The co-located adapter uses the existing master lock and then the relay registry lock, with no reverse callback from UDP processing. There is no exposed unauthenticated room-creation or administrative socket.

## Authentication and freeze contract

All relay routes are POST JSON requests under the ordinary master bearer session and source-IP binding. Non-loopback HTTP connections require actual TLS for the entire API, including `/v1/session` and admission routes. An arbitrary `X-Forwarded-Proto: https` header is ignored. Responses already carry `Cache-Control: no-store`; secrets and request bodies are not logged.

`/v1/relay/provision` accepts:

```json
{
  "lobby": "current-master-lobby-id",
  "match_id": "0123456789abcdef",
  "members": ["admitted-client-id-1", "admitted-client-id-2"]
}
```

Only the lobby owner may provision. The match ID is a nonzero canonical 16-digit lowercase hexadecimal native match epoch. The members list excludes the owner and must exactly match all currently admitted clients; it cannot be a subset, contain duplicates or include reservations that have not completed proof/redeem. Each admitted client must have one seat and a unique native machine in 1..7; the host is machine 0. The master persists that machine assignment when proof redemption succeeds. Party admissions cannot provision a relay until each party peer has a separate identity.

Provisioning requires waiting phase. Under the master lock it snapshots client identity, admission reservation generation and machine assignment, allocates a fresh random relay room, grants the admitted frozen roster and enters loading. A race with the final admission either rejects the outdated freeze or rejects the now-late admission; it cannot produce a partial roster. Relay peer IDs are compact 0..N-1, while native machine IDs may contain gaps for other runtime slots. The response includes the explicit mapping.

Repeated provisioning for the same active epoch and exact roster returns the same caller credential without allocating another room or changing permissions. A different epoch cannot replace an active allocation. An ended epoch cannot be reused. Each lobby permits at most 64 relay epochs; after that it must be recreated. The transport registry limits simultaneously active rooms to 128 and each room to eight peers. A failed allocation or partially failed initial grant closes its temporary room without changing lobby phase or recording a used epoch.

## Credential scope

`/v1/relay/credential` accepts only `lobby` and `match_id`. The authenticated caller determines which secret is returned; supplying another client ID does not impersonate that participant. Reserved, unrelated, expired or departed sessions receive no credential. The owner receives only the owner's secret, not the other players' secrets. Public listing responses include neither relay room IDs nor credentials.

The response contains protocol `united-relay-1`, lobby and match ID, random room epoch, own relay peer ID, own 32-byte secret encoded as canonical unpadded base64url, current channel grants, peer list, native-machine roster, operator-configured relay endpoint, phase and remaining lease. It never accepts a recipient IP from the requester. The UDP registry still enforces room, peer, channel, sequence and validated source endpoint for every datagram; a client changing its local grant cannot escalate the server grant.

`tools/transport_relay/control.py::parse_response` validates this object against the caller's expected lobby, match epoch and assigned native machine. It rejects malformed secrets, duplicate machines, incorrect peer ordering, cross-match responses, invalid endpoint/lease fields and phase-inconsistent channels before constructing a transport Credential.

## Lifecycle and lease

| Master state or event | Relay behavior |
| --- | --- |
| Successful frozen provision | Enters loading; Game, Data and Lobby are granted to confirmed participants |
| loading / playing | All three channels remain allowed; loading may recur for the second round |
| results | Data and Lobby remain; Game is revoked for every peer under one registry lock |
| results to loading/playing | Refused for that epoch; return to waiting and provision a new epoch |
| checking / waiting | Existing allocation closes; no automatic reuse or direct-route downgrade |
| Departed member, Abort or changed reservation generation | Entire frozen allocation closes; the remaining roster is not silently shrunk |
| Participant session expiry | Entire allocation closes at the next master sweep |
| Host closes lobby or `/v1/relay/close` | Allocation closes immediately; exact-epoch close is idempotent |
| Host/control plane stops heartbeating | Relay lease expires independently, even if no more master requests arrive |

The lease never exceeds the master lobby's 45-second lifetime. Only an authenticated owner heartbeat renews it. Credential retrieval, participant polling, UDP traffic and keepalives do not renew it. A relay expiry cannot be revived by a late heartbeat; a new epoch is required after returning to admission. The relay server's periodic sweep enforces the expiry independently of master request traffic.

With the adapter enabled, host heartbeat responses include `relay_status` containing allocated state, match ID, reason and remaining lease, with no secrets. A native integration must treat unexpected allocation loss as a transport failure and end or restart the frozen match explicitly. It must not continue by admitting strangers or falling back to unverified direct endpoints. Registry/phase changes are all-or-nothing relative to UDP processing; counters, capacity and old Abort requests cannot remove a newer reservation generation.

## Reservation bootstrap and lobby continuity

After reserve or Quick Play, either participant requests `/v1/relay/bootstrap` with `lobby` and `reservation`. Only the lobby owner and the exact reserved client may retrieve credentials. Creation requires a waiting lobby, one reserved seat and no existing direct challenge. It creates a separate random two-peer room with **Lobby channel 3 only**: host peer 0, joining client peer 1. Each caller receives only its own secret. Pending lifetime is bounded by the original 20-second reservation and cannot be renewed by polling or host heartbeat. At most seven active bootstrap routes fit a lobby; the global metadata limit is 1024, with the shared registry's stricter 128-room bound.

A host can set `relay_required:true` when creating the lobby, only while the operator adapter is enabled. The strict boolean defaults to false and remains immutable for that lobby. Every public lobby object, including the object returned by reserve and Quick Play, carries it. Required-relay lobbies refuse direct Challenge/Redeem even before any bootstrap room exists. This lets a native host select relay once and joining clients follow the reserved lobby contract automatically. It does not enable the master client or operator relay globally. Existing direct and optional-bootstrap lobbies remain supported.

The credential response is:

```json
{
  "protocol": "united-relay-bootstrap-1",
  "lobby": "lobby-id", "reservation": "reservation-id",
  "room": "0123456789abcdef0123456789abcdef",
  "peer": 1, "remote_peer": 0,
  "secret": "canonical-unpadded-base64url-32-byte-own-secret",
  "members": [0, 1], "channels": [3], "stage": "pending",
  "endpoint": {"ip": "127.0.0.1", "port": 41000}, "expires_in": 20,
  "route": {"kind": "relay", "room": "0123456789abcdef0123456789abcdef",
            "peer": 1, "endpoint": "relay/0123456789abcdef0123456789abcdef/1"}
}
```

The route always identifies the joining peer, even in the host's credential response. The host discovers requests through owner-only `/v1/relay/bootstrap-list` with `lobby`. Its response is `{"bootstraps":[{"reservation":"id","room":"32-lowercase-hex","stage":"pending","expires_in":20}]}` with no secrets. Stage may also be `admitted_lobby`, with remaining lifetime at most 45 seconds. Empty lists are valid; closed tombstones are omitted.

Both peers first complete U2RL endpoint validation. The client sends its existing U2MA Ticket through this room. The host submits the existing Challenge request with additional `relay_room` and integer `relay_peer:1`, and uses `relay/<room>/1` as `endpoint`. These typed route fields enter the signed challenge payload alongside lobby, reservation, challenge ID and assigned native machine. The client validates all claims against its own reservation and room before HMAC signing. Redeem repeats the identical route fields and still requires the valid proof key response. Merely owning a bootstrap credential never admits a lobby member or grants Game/Data. A chosen relay route cannot fall back to direct admission in the same reservation; switching requires cancellation and a fresh reservation.

Successful Redeem promotes the same pair room to `admitted_lobby` without rotating its secrets. Only the authenticated host heartbeat renews it, bounded by the lobby's 45-second lease. Cached Redeem recovery does not renew or recreate it. Waiting longer than ten seconds, or past the redemption cache's 120 seconds, does not disconnect an otherwise live lobby. Departure, Abort, host loss, session expiry and lease expiry close the exact reservation generation. A delayed old proof or Abort cannot affect a newer join. Allocation failure closes any partial room and leaves admission untouched.

Frozen match provisioning remains separate. It does not implicitly destroy pair routes. Once every frozen peer has validated its new relay endpoint, the host may call `/v1/relay/bootstrap-close` with `lobby`, `reservation`, `room` and `match_id`. The service requires that exact admitted reservation in the active frozen roster and all frozen endpoints bound. It returns `{"closed":true}`; exact retries remain idempotent while its bounded tombstone exists. No credentials can reopen that closed pair. The native caller must switch route mappings and drain old queues before closing, and must close remaining pair routes explicitly. Service endpoint validation is not proof of game-level full-mesh readiness.

`control.py::parse_bootstrap` validates caller role, room, route, grants and lifetime. `bootstrap_proof` validates the signed typed claims before signing. `test_bootstrap.py` carries actual bounded U2MA envelopes through real relay sockets, completes HTTP proof redemption, verifies waiting continuity, rejects premature migration, then switches to the frozen game channel. Host and client never send UDP directly to each other in that test.

## Native integration seam

The host launch must await provisioning and distribute the authenticated room/epoch mapping; every participant retrieves its own credential and completes its relay path before the existing full-mesh loading barrier permits gameplay. The native heartbeat lifecycle must coordinate with provision's transition to loading, so a stale waiting heartbeat cannot close the new allocation. Native peer IDs must be mapped through the returned roster rather than assumed equal to sparse native machine IDs. A host needs at most seven pair workers plus one frozen-room worker during migration.

The native coordinator keeps actual game ports and allocates host-local logical guest IPs from 240.0.0.2 through 240.0.0.8; these are intercepted route identifiers and must never reach an OS direct send. The first valid Hello pins its port before admission runs. Existing lobby rosters distribute the logical addresses, while authenticated frozen credentials supply the separate peer-to-machine mapping. A guest switches its own lobby route when its frozen worker is Ready; the host retains pair routes until the service confirms every frozen endpoint and closes each pair. Explicit teardown resets interception; socket closure during map loading does not.

Bootstrap discovery runs every three seconds before launch, admitted credentials refresh every eight seconds, and pending credentials are not repeatedly refreshed. Frozen credentials also refresh every eight seconds, and the host serializes initial migration probes at one per second. `test_control_budget.py` uses eight real HTTP clients sharing one observed source address through admission, a waiting lobby and two simulated loading cycles. This exceeds the previous 120/IP ceiling. The current service allows 256/IP while retaining 120/session and the existing 16-session/IP cap. These are control-plane limits, independent of relay datagram quotas.

Native Game/Data/Lobby send/receive translation, OS socket-readiness/wakeup, authenticated local injection or proxy-roster mapping, measured TNL datagram size, public encryption/congestion behavior and Internet validation remain separate validation requirements. The UDP prototype authenticates but does not encrypt gameplay. See [the transport design](../transport_relay/README.md) for wire and queue bounds. This service implementation changes no installed game files or public deployment configuration.
