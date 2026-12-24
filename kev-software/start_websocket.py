#!/usr/bin/env python3
"""Wait for the robot (kevin.local) to appear, then start the WebSocket server.

The P4 advertises itself over mDNS as kevin.local. This launcher polls mDNS
with a fresh A-record query (so stale resolver caches cannot fool it) and
starts src/api/websocket_pc-p4.py as soon as the robot answers. The server
then advertises the PC as bob.local and keeps running until Ctrl+C.
"""

import argparse
import os
import socket
import struct
import sys
import time
from pathlib import Path

_HERE = Path(__file__).resolve().parent
_VENV_PYTHON = _HERE.parent / "venv" / "bin" / "python"
_SERVER = _HERE / "websocket_pc-p4.py"


def _ensure_venv():
    """Re-exec with the project venv when started via the system Python."""
    if not _VENV_PYTHON.exists():
        return
    if Path(sys.executable).resolve() == _VENV_PYTHON.resolve():
        return
    os.execv(str(_VENV_PYTHON), [str(_VENV_PYTHON), __file__, *sys.argv[1:]])


def _lan_ipv4():
    try:
        sys.path.insert(0, str(_HERE))
        from mdns_publisher import local_ipv4
        return local_ipv4()
    except Exception:
        return "0.0.0.0"


def _query_packet(hostname):
    labels = [label for label in hostname.strip(".").split(".") if label]
    qname = b"".join(bytes([len(label)]) + label.encode("ascii")
                     for label in labels) + b"\x00"
    # Standard query, one question, A record, class IN.
    return (struct.pack("!HHHHHH", 0, 0, 1, 0, 0, 0)
            + qname + struct.pack("!HH", 1, 1))


def _read_name(data, offset):
    labels = []
    end = offset
    jumped = False
    seen = set()
    while offset < len(data):
        length = data[offset]
        if length == 0:
            if not jumped:
                end = offset + 1
            break
        if length & 0xC0 == 0xC0:
            if offset + 1 >= len(data):
                return None, end
            pointer = ((length & 0x3F) << 8) | data[offset + 1]
            if not jumped:
                end = offset + 2
            jumped = True
            if pointer in seen:
                return None, end
            seen.add(pointer)
            offset = pointer
            continue
        offset += 1
        if offset + length > len(data):
            return None, end
        labels.append(data[offset:offset + length].decode("ascii", "ignore"))
        offset += length
        if not jumped:
            end = offset
    return ".".join(labels).lower(), end


def _parse_a_response(data, hostname):
    if len(data) < 12:
        return None
    _, flags, questions, answers, _, _ = struct.unpack("!HHHHHH", data[:12])
    if not flags & 0x8000:
        return None
    offset = 12
    for _ in range(questions):
        name, offset = _read_name(data, offset)
        if name is None or offset + 4 > len(data):
            return None
        offset += 4
    target = hostname.strip(".").lower()
    for _ in range(answers):
        name, offset = _read_name(data, offset)
        if name is None or offset + 10 > len(data):
            return None
        rtype, rclass, _, rdlength = struct.unpack("!HHIH", data[offset:offset + 10])
        offset += 10
        rdata = data[offset:offset + rdlength]
        offset += rdlength
        if (name == target and rtype == 1 and (rclass & 0x7FFF) == 1
                and rdlength == 4):
            return socket.inet_ntoa(rdata)
    return None


def resolve_mdns_ipv4(hostname, timeout=1.5, interface_ip=None):
    """Return the IPv4 address for hostname from a fresh mDNS A query."""
    interface_ip = interface_ip or _lan_ipv4()
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
    try:
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        if hasattr(socket, "SO_REUSEPORT"):
            try:
                sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
            except OSError:
                pass
        try:
            sock.bind(("", 5353))
        except OSError:
            sock.bind(("", 0))

        multicast = socket.inet_aton("224.0.0.251")
        if interface_ip and interface_ip != "0.0.0.0":
            mreq = struct.pack("4s4s", multicast, socket.inet_aton(interface_ip))
            try:
                sock.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, mreq)
            except OSError:
                pass
            sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF,
                            socket.inet_aton(interface_ip))
        sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_LOOP, 1)
        sock.settimeout(timeout)

        packet = _query_packet(hostname)
        sock.sendto(packet, ("224.0.0.251", 5353))
        deadline = time.monotonic() + timeout
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return None
            sock.settimeout(remaining)
            try:
                data, _ = sock.recvfrom(4096)
            except socket.timeout:
                return None
            address = _parse_a_response(data, hostname)
            if address:
                return address
    except OSError:
        return None
    finally:
        sock.close()


def main():
    parser = argparse.ArgumentParser(
        description="Wait for kevin.local over mDNS, then start the "
                    "PC WebSocket server."
    )
    parser.add_argument("--hostname", default="kevin.local",
                        help="mDNS hostname to wait for (default: kevin.local)")
    parser.add_argument("--interval", type=float, default=2.0,
                        help="seconds between mDNS probes (default: 2)")
    parser.add_argument("--timeout", type=float, default=1.5,
                        help="mDNS probe timeout in seconds (default: 1.5)")
    args = parser.parse_args()

    _ensure_venv()

    hostname = args.hostname
    print(f"waiting for {hostname} over mDNS...", flush=True)
    last_notice = time.monotonic()
    while True:
        address = resolve_mdns_ipv4(hostname, timeout=args.timeout)
        if address:
            print(f"detected {hostname} -> {address}; "
                  "starting WebSocket server", flush=True)
            break
        now = time.monotonic()
        if now - last_notice >= 30.0:
            print(f"still waiting for {hostname}...", flush=True)
            last_notice = now
        time.sleep(max(0.0, args.interval))

    os.chdir(_HERE)
    os.execv(sys.executable, [sys.executable, str(_SERVER)])


if __name__ == "__main__":
    main()
