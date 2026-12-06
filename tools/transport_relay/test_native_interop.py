"""Exercise the production x86 client against the existing Python UDP relay."""
import argparse
import queue
import socket
import subprocess
import threading
import time
from pathlib import Path

from client import Peer
from protocol import Frame, Kind, Policy
from relay import Directory, Server


class Native:
    def __init__(self, executable):
        self.process = subprocess.Popen([str(executable)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.PIPE, text=True, bufsize=1)
        self.lines = queue.Queue()
        self.reader = threading.Thread(target=self.read, daemon=True)
        self.reader.start()

    def read(self):
        for line in self.process.stdout:
            self.lines.put(line.strip())
        self.lines.put("closed")

    def command(self, value):
        self.process.stdin.write(value + "\n")
        self.process.stdin.flush()
        result = self.lines.get(timeout=2)
        assert result != "closed", "native transport exited unexpectedly"
        return result

    def accepted(self, value):
        deadline = time.monotonic() + 2
        while time.monotonic() < deadline:
            if self.command(value) == "ok":
                return
            time.sleep(.002)
        raise AssertionError("native API remained busy or refused operation")

    def install(self, credential, port, serial=1, lifetime=60000):
        members = sum(1 << p for p in credential.members)
        channels = sum(1 << c for c in credential.channels)
        # Test-only credential IPC; never expose secrets through process arguments/logs.
        self.accepted(f"install {serial} {credential.room.hex()} {credential.secret.hex()} "
                      f"{credential.peer} {members} {channels} {port} {lifetime}")

    def status(self):
        result = self.command("status").split()
        return tuple(map(int, result[1:])) if result[0] == "status" else None

    def send(self, serial, target, channel, data):
        self.accepted(f"send {serial} {target} {channel} {data.hex() or '-'}")

    def poll(self):
        result = self.command("poll").split()
        if result[0] != "data":
            return None
        return int(result[1]), int(result[2]), int(result[3]), bytes.fromhex(result[4]) if result[4] != "-" else b""

    def close(self):
        if self.process.poll() is None:
            self.process.stdin.write("quit\n")
            self.process.stdin.flush()
            try:
                self.process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait(timeout=2)
        assert self.process.returncode == 0, "native transport shutdown failed"


class ImpairedDirectory(Directory):
    def __init__(self):
        super().__init__()
        self.duplicate = False
        self.drop_middle = False
        self.reorder = False
        self.held = None

    def receive(self, wire, address):
        result = super().receive(wire, address)
        output = []
        for data, target in result:
            frame = Frame.peek(data)
            if frame.kind == Kind.FORWARD:
                if self.reorder and frame.count > 1 and frame.index == 0:
                    self.held = (data, target)
                    continue
                if self.drop_middle and frame.count > 1 and frame.index == 1:
                    self.drop_middle = False
                    continue
                if self.duplicate:
                    output.append((data, target))
            output.append((data, target))
            if self.reorder and frame.kind == Kind.FORWARD and frame.index + 1 == frame.count and self.held:
                output.append(self.held)
                self.held = None
        return output


def wait(predicate, peer=None, timeout=4):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if peer:
            peer.step()
        if predicate():
            return
        time.sleep(.002)
    raise AssertionError("native/Python relay did not converge")


def run(executable):
    directory = ImpairedDirectory()
    room, credentials = directory.allocate(3, lifetime=60, channels=(1, 2, 3))
    natives = [Native(executable), Native(executable)]
    python_peer = None
    try:
        with Server(directory=directory) as server:
            for native, credential in zip(natives, credentials):
                native.install(credential, server.address[1])
            python_peer = Peer(credentials[2], server.address, policy=Policy.RELAY)
            wait(lambda: all((s := n.status()) and s[0] == 2 for n in natives) and python_peer.bound, python_peer)
            received = [[], []]

            def drain():
                for index, native in enumerate(natives):
                    packet = native.poll()
                    if packet:
                        received[index].append(packet)

            directory.duplicate = True
            directory.reorder = True
            expected = []
            for channel in (1, 2, 3):
                for size in (0, 1, 1024, 1025, 8192):
                    payload = bytes((channel * 13 + i) % 256 for i in range(size))
                    natives[0].send(1, 1, channel, payload)
                    expected.append((1, 0, channel, payload))
                    wait(lambda: (drain() or True) and len(received[1]) == len(expected), python_peer)
            assert received[1] == expected, "all three channels must preserve exact opaque datagrams"
            for channel in (1, 2, 3):
                payload = b"python-to-native/" + bytes([channel]) * 3000
                assert python_peer.send(0, channel, payload)
                wait(lambda: (drain() or True) and bool(received[0]), python_peer)
                assert received[0].pop(0) == (1, 2, channel, payload)
                natives[1].send(1, 2, channel, payload)
                wait(lambda: bool(python_peer.received), python_peer)
                assert python_peer.received.popleft() == (1, channel, payload)
            directory.duplicate = False
            directory.reorder = False

            # One missing fragment loses only that datagram, never later messages.
            received[1].clear()
            directory.drop_middle = True
            natives[0].send(1, 1, 1, b"lost-fragment" * 500)
            natives[0].send(1, 1, 1, b"later-survives")
            wait(lambda: (drain() or True) and bool(received[1]), python_peer)
            assert received[1] == [(1, 0, 1, b"later-survives")]

            # Replayed and malformed authenticated-direction traffic from the real relay socket.
            with directory.lock:
                destination = directory.rooms[room]["peers"][0]
                endpoint = destination.endpoint
                replay = directory.output(destination, Kind.FORWARD, 2, 1, b"once", message=900)
            server.socket.sendto(replay, endpoint)
            server.socket.sendto(replay, endpoint)
            server.socket.sendto(replay[:-1] + bytes([replay[-1] ^ 1]), endpoint)
            server.socket.sendto(replay + b"bad-size", endpoint)
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as foreign:
                foreign.sendto(replay, endpoint)
            wait(lambda: (drain() or True) and bool(received[0]), python_peer)
            assert received[0].pop(0) == (1, 1, 2, b"once")
            assert (status := natives[0].status()) and status[3] >= 3

            old_port = natives[0].status()[2]
            natives[0].accepted("rebind")
            wait(lambda: (s := natives[0].status()) and s[0] == 2 and s[2] != old_port, python_peer)
            assert python_peer.send(0, 3, b"after-rebind")
            wait(lambda: (drain() or True) and bool(received[0]), python_peer)
            assert received[0].pop(0) == (1, 2, 3, b"after-rebind")

            # Keepalive must preserve actual server endpoint leases without another bind.
            with directory.lock:
                before_seen = directory.rooms[room]["peers"][0].seen
            wait(lambda: directory.rooms[room]["peers"][0].seen > before_seen + 3,
                 python_peer, timeout=7)
            assert (status := natives[0].status()) and status[0] == 2 and status[5] == 2

            # Local grant/TTL renewal retains the same replay and sequence spaces.
            natives[0].install(credentials[0], server.address[1], lifetime=700)
            wait(lambda: (s := natives[0].status()) and s[0] == 4, python_peer)
            assert natives[0].command("send 1 1 1 01") == "busy"
            natives[0].accepted("withdraw")
            assert natives[0].poll() is None
            new_room, new_credentials = directory.allocate(3, lifetime=30, channels=(3,))
            python_peer.close()
            python_peer = Peer(new_credentials[2], server.address, policy=Policy.RELAY)
            for native, credential in zip(natives, new_credentials):
                native.install(credential, server.address[1], serial=2)
            wait(lambda: all((s := n.status()) and s[0] == 2 and s[1] == 2 for n in natives) and python_peer.bound, python_peer)
            assert natives[0].command("send 1 1 3 01") == "busy"
            assert natives[0].command("send 2 1 1 01") == "busy"
            natives[0].send(2, 1, 3, b"new-allocation")
            received[1].clear()
            wait(lambda: (drain() or True) and bool(received[1]), python_peer)
            assert received[1] == [(2, 0, 3, b"new-allocation")]
            # The relay independently enforces expiry even while a client retains a grant.
            with directory.lock:
                directory.rooms[new_room]["expires"] = directory.clock() - 1
                directory.expire(directory.clock())
            forwarded = directory.stats["forwarded"]
            natives[0].send(2, 1, 3, b"expired-server-room")
            start = time.monotonic()
            wait(lambda: time.monotonic() - start > .05, python_peer)
            assert directory.stats["forwarded"] == forwarded and natives[1].poll() is None
            assert directory.stats["forwarded"] >= 50 and directory.stats["bound"] >= 7
            assert new_room != room
        print("Native x86/Python U2RL: three peers, all channels, fragments, duplicates/loss, authentication, rebind, TTL and allocation fences passed")
    finally:
        if python_peer:
            python_peer.close()
        for native in natives:
            native.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=Path, required=True)
    run(parser.parse_args().exe.resolve())
