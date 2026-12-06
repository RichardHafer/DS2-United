"""Run three approved simulated peers through an ephemeral loopback relay, then stop."""
import contextlib
import time

from client import LocalAdapter, Peer, udp_socket
from protocol import Policy
from relay import Directory, Server


def run():
    directory = Directory()
    room, credentials = directory.allocate(3)
    with contextlib.ExitStack() as cleanup:
        server = cleanup.enter_context(Server(directory=directory))
        applications, adapters = [], []
        for credential in credentials:
            # The demo substitutes a trusted successful-admission callback.
            credential = directory.authorize(room, credential.peer, (1, 2, 3))
            apps = {channel: cleanup.enter_context(udp_socket()) for channel in (1, 2, 3)}
            applications.append(apps)
            peer = Peer(credential, server.address, policy=Policy.RELAY)
            cleanup.callback(peer.close)
            adapter = LocalAdapter(peer, {channel: sock.getsockname() for channel, sock in apps.items()})
            cleanup.callback(adapter.close)
            adapters.append(adapter)
        deadline = time.monotonic() + 5
        while not all(adapter.peer.bound for adapter in adapters):
            if time.monotonic() >= deadline:
                raise RuntimeError("binding deadline exceeded")
            for adapter in adapters:
                adapter.step()
            time.sleep(0.001)
        expected, received = {}, {}
        for source in range(3):
            for target in range(3):
                if source == target:
                    continue
                for channel in (1, 2, 3):
                    payload = (f"peer {source} to {target}, channel {channel}; ".encode()) * 100
                    expected[(source, target, channel)] = payload
                    applications[source][channel].sendto(payload, adapters[source].addresses[(target, channel)])
        while len(received) < len(expected):
            if time.monotonic() >= deadline:
                raise RuntimeError("delivery deadline exceeded")
            for target, adapter in enumerate(adapters):
                adapter.step()
                for channel, sock in applications[target].items():
                    while True:
                        try:
                            payload, address = sock.recvfrom(8193)
                        except BlockingIOError:
                            break
                        source = next(peer for (peer, ch), endpoint in adapter.addresses.items() if ch == channel and endpoint == address)
                        received[(source, target, channel)] = payload
            time.sleep(0.001)
        if received != expected:
            raise RuntimeError("opaque datagram mismatch")
        print(f"Loopback relay passed: 3 peers, 3 channels, {len(received)} directed socket paths, {sum(map(len, received.values()))} payload bytes.")
        print("No game, router, public listener or external service was used. All sockets are closing.")


if __name__ == "__main__":
    run()
