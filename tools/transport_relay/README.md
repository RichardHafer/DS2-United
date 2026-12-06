# United transport relay prototype

This isolated prototype forwards opaque UDP datagrams through a provisioned relay. A peer sends all three channels through one outbound UDP socket, so peers do not need to accept unsolicited Internet traffic from one another. It can supply the missing route through CGNAT or restrictive NAT when outbound UDP to the relay is allowed. Networks that block UDP entirely still need another transport. Nothing here contacts Steam SDR, Blaze, Vandal infrastructure or an external server.

The transport provides an isolated reference implementation. An optional, disabled-by-default [master control adapter](../master_server/RELAY_CONTROL.md) provisions reservation-bound lobby bootstrap and frozen admitted sessions. Native helpers and runtime routing consume this contract separately. No game installation or public service is modified. This is a local executable proof of the route and admission boundaries, not an Internet/PvP validation.

Run from the United repository with Python 3.10 or later; the tests were run on Python 3.12 on Windows:

```powershell
python -I -m unittest discover -s tools/transport_relay -p test_transport.py -v
python tools/transport_relay/demo.py
```

The demo creates an ephemeral loopback relay, three peers and three application sockets per peer. It sends through all 18 directed peer/channel paths, compares the original opaque payloads, and closes everything. The tests additionally exercise all 168 directed paths for eight peers in the pure core. No subprocess, persistent background service, firewall rule or router change is needed.

## Components and trust boundary

| File | Responsibility |
| --- | --- |
| protocol.py | Fixed binary envelope, direction/channel-specific HMAC keys, replay window, fragmentation reassembly and direct-route policy |
| relay.py | Bounded room registry, authenticated source binding, quotas, expiry and UDP forwarding |
| client.py | Explicitly opted-in peer, keepalive/rebinding, bounded queues and loopback application socket adapter |
| control.py | Strict validation of the authenticated master's per-participant credential response |
| test_transport.py | Pure protocol/core tests plus real UDP peer, loss, reordering and cleanup tests |
| demo.py | Bounded standalone three-peer demonstration |

`Directory.allocate(2..8)` is a trusted in-process control-plane API, never a UDP command. It generates a random 128-bit allocation/session epoch and a different random 256-bit secret for each peer. The default grant is lobby-only. `authorize(room, peer, channels)` can grant game/data after authenticated admission, `revoke` removes a peer, `renew` extends the allocation, and `close` removes it. No UDP listener exposes these methods. A public client cannot invent a recipient address, renew a room, grant itself a channel or reinstall a revoked credential through UDP. The optional master HTTP routes enforce owner/frozen-participant authorization separately.

The optional master integration binds grants to the master lobby, native match epoch, reservation generation and admitted client. It freezes the complete admitted roster and returns an explicit relay-peer/native-machine mapping. Only the authenticated participant receives its own secret. Abort, departure, host close and allocation expiry revoke the frozen room. The standalone relay checks both source and destination channel grants, so an admitted sender cannot send native traffic to a pending client. Per-peer secrets must never be broadcast in lobby packets or written to ordinary logs. A separate two-peer, lobby-only bootstrap carries the existing ticket/challenge/proof before admission, retains the lobby route while waiting, then closes explicitly after frozen relay endpoints validate. Bootstrap never grants Game or Data.

The current control adapter shares this object with the master service; its combined tests use authenticated HTTP on loopback and enforce TLS for all API routes outside loopback. Separate processes would still need an authenticated private control connection. Operator deployment and the native consumer are not configured by these tests.

## Wire and endpoint binding

The network-order U2RL version-1 header binds kind, channel, source peer, destination peer, allocation epoch, sequence, message ID, fragment index/count and exact payload length. A 32-byte HMAC-SHA256 covers the complete header and payload. The key is derived separately for upstream/downstream and each channel. Both directions use independent counters and a 256-packet replay window. Peers authenticate forwarded packets with their own downstream key; the relay is trusted to assert the sender.

The relay never forwards to an IP supplied in a payload. It resolves a destination peer ID inside the same allocated room to a validated endpoint. Game, data and lobby channels remain distinct. A forward produces exactly one datagram of the same size, with no multicast or amplification command.

Initial binding and NAT rebinding use this sequence:

1. The peer sends an authenticated Hello containing a fresh client nonce and padding.
2. The relay returns an equally sized authenticated Challenge to the observed UDP source. It contains that nonce and a fresh random challenge. Only one pending candidate exists per allocated peer, with a three-second expiry.
3. The peer accepts a Challenge only from its provisioned relay address, for its allocation and current nonce. It returns an authenticated Proof.
4. The relay accepts Proof only from that exact candidate endpoint with the live challenge. Only then does it replace the active endpoint. A captured Hello or Proof cannot change the endpoint by replay.

The established route stays active until a replacement is proven. Client rebinding preserves monotonic replay counters but clears unsent application frames. Keepalives run every five seconds and receive authenticated acknowledgement. The relay forgets an idle endpoint after 15 seconds. The client notices a silent path after 12 seconds and attempts a fresh binding, failing closed after a further ten-second handshake window. Renewal is a separate trusted operation; keepalive does not extend an allocation indefinitely.

These are return-path validation principles, not an implementation of QUIC. The relevant primary reference is [RFC 9000 section 8, Address Validation](https://www.rfc-editor.org/rfc/rfc9000.html#section-8).

## Bounds and UDP behavior

| Bound | Prototype value |
| --- | --- |
| Allocation count / peers per allocation | 128 / 8 |
| Allocation lifetime | 60 seconds by default; trusted renewal, maximum 600 seconds per renewal |
| Inner datagram / outer UDP payload | 8192 bytes / at most 1101 bytes |
| Fragments / reassembly lifetime | At most 8 / 1 second |
| Pending reassembly / fragment bytes per peer | 32 messages / 64 KiB |
| Send queue / queue age | 128 fragments / 250 ms |
| Received complete datagrams | 64, at most 512 KiB payload |
| Per-peer traffic ceiling | 256 KiB/s and 500 packets/s; bursts 64 KiB and 128 packets |
| Per-room traffic ceiling | 2 MiB/s, 512 KiB burst |
| Global pre-authentication ingress | 4 MiB/s and 8000 packets/s; bursts 1 MiB and 2000 packets |
| Per-peer control traffic | 2 packets/s, burst 4 |
| Socket work per server/client iteration | At most 64 datagrams |

Fragmentation is at the application layer. Duplicate/reordered fragments reconstruct once; any lost fragment discards only that message after expiry. A later complete message is not held behind it. The bridge does not add reliability or ordered delivery, preserving UDP semantics for the existing native protocol. Oversized messages are refused instead of silently truncated. Native maximum TNL datagram size still needs measurement before selecting a production inner limit.

The limits bound work and memory. Fixed ceilings are not adaptive Internet congestion control, and 1101-byte UDP payloads are not a proof of every path's MTU. Production needs congestion behavior and path MTU validation consistent with [RFC 8085 sections 3.1 and 3.2](https://www.rfc-editor.org/rfc/rfc8085.html#section-3.1). HMAC comparison uses [Python's constant-time compare_digest API](https://docs.python.org/3/library/hmac.html#hmac.compare_digest). The prototype authenticates but does not encrypt gameplay; a production design needs an audited encrypted datagram transport or equivalent reviewed confidentiality layer.

## Direct, LAN and relay selection

Direct-only remains the policy default. The helper admits public unicast IPv4 destinations in that mode. RFC1918 candidates require an explicit private-LAN choice and the already established condition that host and client share the same service-observed public address. Loopback, link-local, multicast, malformed and unspecified addresses are rejected by the direct-route helper. The local adapter's loopback addresses are an explicit test boundary, not public direct-route candidates.

Relay is separately opt-in and requires a provisioned credential. A failed direct route must not silently connect to an arbitrary relay URL. No automatic port mapping, UPnP, public route probing or UDP-over-TCP fallback is implemented here. A mixed direct/relay mesh also needs a shared authenticated route plan; this prototype deliberately uses one relay path for every peer pair.

## Native integration seam for review

The current verified native `OnSocketSendto`/`OnSocketRecvfrom` wrappers are a candidate seam for the game channel. The United data channel and lobby use their own raw Winsock calls, so those paths need the same transport facade. Routing only TNL would leave readiness, lobby admission, score replication and end-of-match barriers broken behind CGNAT.

The proposed worker-facing contract is:

```text
InstallAllocation(room_epoch, own_relay_peer, credential, relay_endpoint, authenticated_route_table)
QueueDatagram(channel, destination_relay_peer, opaque_bytes) -> accepted / unavailable / too_large / queue_full
PollDatagram() -> room_epoch, channel, source_relay_peer, opaque_bytes
UpdateChannelGrant(credential_from_authenticated_control_plane)
RebindOutboundSocket()
WithdrawAllocation()
```

The route table must map relay peer IDs to the admitted native machine and logical game/data/lobby endpoints for that allocation. Receive-side translation must restore those logical endpoints before existing source/roster gates run. Old allocation queues must be drained or discarded at close, with no downgrade to unauthenticated direct traffic. Preserve whole datagrams, `WSAEWOULDBLOCK` behavior and caller buffer limits. The game thread must never wait for the relay or the control plane.

An in-memory receive queue alone is insufficient if native code calls recvfrom only after OS socket readiness. The next integration review must inspect the existing select/ioctl/readiness path. A worker can wake the real channel socket with an authenticated local shim and let the existing receive wrapper validate/translate it, or use explicit local proxy endpoints with a coherent roster mapping. Neither option is installed here. The demonstration uses per-peer/per-channel loopback proxy sockets, checks the exact registered local application source, and preserves opaque datagrams and distinct source sockets; its arbitrary ephemeral ports are not yet a drop-in replacement for United's game-port +1000/+2000 convention.

No additional runtime dependency is used for this proof: Python standard library only. A native parity helper would need Winsock, a worker/event lifetime, bounded queues and the existing BCrypt HMAC facility. Public encryption/congestion support may add another transport dependency and needs a separate choice compatible with the x86 ASI. No Steam entitlement or undocumented relay service is assumed.

## Validation and remaining work

The 15 tests cover frame bounds, tampering, direction/peer/room/channel binding, replay/reordering, fragment loss and expiry, allocation and data quotas, no arbitrary forwarding, endpoint challenge/rebinding, room/endpoint expiry, lobby-only grants, revocation, startup cleanup, wrong local source, all eight-peer routes and three actual peer socket adapters. Real UDP tests also deliver an 8192-byte message from reverse-ordered fragments, lose another fragment without blocking a later datagram, and preserve an empty UDP datagram. Windows UDP ICMP reset notifications are counted and do not terminate the relay loop.

The optional master adapter supplies authenticated reservation bootstrap, frozen-session provisioning and a peer/native-machine mapping. Its real HTTP/relay test carries the bounded native admission envelope through Ticket, Challenge, Proof and Redeem without direct UDP, preserves an admitted lobby beyond ten seconds and migrates to the frozen match room. Still required before publication: native send/receive/readiness parity, measured native datagram sizes, encrypted transport, congestion and MTU behavior, external-network validation, operator deployment and abuse testing. Native helper tests are a separate checkpoint from actual game socket integration. No game test is requested by this prototype.
