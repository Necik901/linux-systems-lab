#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Integration tests for the epoll echo server. Standard library only.

Usage: python3 test_echo.py [host] [port]
Exit status: 0 if every check passed, 1 otherwise, 2 if the server is unreachable.
"""
import random
import socket
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor

HOST = sys.argv[1] if len(sys.argv) > 1 else "127.0.0.1"
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 9000
TIMEOUT = 15.0

checks = 0
failures = 0


def check(name, cond, detail=""):
    global checks, failures
    checks += 1
    if cond:
        print(f"  [PASS] {name}")
    else:
        failures += 1
        print(f"  [FAIL] {name} {detail}".rstrip())
    sys.stdout.flush()


def connect():
    s = socket.create_connection((HOST, PORT), timeout=TIMEOUT)
    s.settimeout(TIMEOUT)
    return s


def recv_exact(s, n):
    buf = bytearray()
    while len(buf) < n:
        chunk = s.recv(min(65536, n - len(buf)))
        if not chunk:
            break
        buf.extend(chunk)
    return bytes(buf)


def test_small_echo():
    with connect() as s:
        msg = b"hello epoll\n"
        s.sendall(msg)
        got = recv_exact(s, len(msg))
        check("single client: small message echoed", got == msg, f"got={got!r}")


def test_large_echo():
    # 1 MiB is far larger than the socket buffers, so the server must keep
    # reading while its output buffer is full and resume once it drains.
    size = 1 << 20
    payload = bytes(random.getrandbits(8) for _ in range(4096)) * (size // 4096)
    received = bytearray()
    errors = []

    def reader(sock):
        try:
            while len(received) < size:
                chunk = sock.recv(65536)
                if not chunk:
                    break
                received.extend(chunk)
        except OSError as exc:  # pragma: no cover - only on failure
            errors.append(exc)

    with connect() as s:
        t = threading.Thread(target=reader, args=(s,), daemon=True)
        t.start()
        s.sendall(payload)
        t.join(TIMEOUT)
    check(
        "1 MiB payload echoed intact (exercises back-pressure)",
        len(received) == size and bytes(received) == payload and not errors,
        f"got {len(received)} bytes, errors={errors}",
    )


def test_half_close():
    payload = b"x" * (4096 * 8)
    received = bytearray()
    eof = False
    with connect() as s:
        s.sendall(payload)
        s.shutdown(socket.SHUT_WR)
        while True:
            chunk = s.recv(65536)
            if not chunk:
                eof = True
                break
            received.extend(chunk)
    check(
        "half-close: all data echoed, then server closes (EOF)",
        eof and bytes(received) == payload,
        f"eof={eof}, got {len(received)} of {len(payload)} bytes",
    )


def _client_session(idx, rounds=50, max_size=8192):
    rnd = random.Random(1000 + idx)
    with connect() as s:
        for _ in range(rounds):
            msg = rnd.randbytes(rnd.randint(1, max_size))
            s.sendall(msg)
            if recv_exact(s, len(msg)) != msg:
                return False
    return True


def test_concurrent_clients(n=32):
    with ThreadPoolExecutor(max_workers=n) as ex:
        results = list(ex.map(_client_session, range(n)))
    check(
        f"{n} concurrent clients x 50 messages echoed in order",
        all(results),
        f"{results.count(False)} client(s) failed",
    )


def test_byte_trickle():
    with connect() as s:
        msg = b"byte-at-a-time"
        for i in range(len(msg)):
            s.send(bytes([msg[i]]))
            time.sleep(0.002)
        got = recv_exact(s, len(msg))
        check("byte-at-a-time sends arrive in order", got == msg, f"got={got!r}")


def wait_for_server():
    for _ in range(50):
        try:
            with socket.create_connection((HOST, PORT), timeout=1):
                return True
        except OSError:
            time.sleep(0.1)
    return False


def main():
    print(f"target: {HOST}:{PORT}")
    if not wait_for_server():
        print(f"server not reachable on {HOST}:{PORT}")
        return 2

    tests = [
        test_small_echo,
        test_byte_trickle,
        test_half_close,
        test_large_echo,
        test_concurrent_clients,
    ]
    for t in tests:
        try:
            t()
        except Exception as exc:  # noqa: BLE001 - report and keep going
            check(t.__name__, False, f"exception: {exc!r}")

    print(f"\n{checks} checks, {failures} failure(s)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
