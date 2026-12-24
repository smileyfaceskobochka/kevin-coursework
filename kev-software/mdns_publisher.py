"""Advertise the PC WebSocket server as ``bob.local`` over mDNS.

The P4 dials the PC WebSocket server as a client. Using the mDNS name instead
of the PC's current DHCP address keeps ``ws://bob.local:8000/ws`` stable when
the router hands out a new lease. This module uses the pure-Python ``zeroconf``
package, so it needs neither root nor a system Avahi daemon, and it only
advertises while the WebSocket server is running.
"""

import os
import socket
import struct
import sys

DEFAULT_HOSTNAME = os.environ.get("BOB_MDNS_HOSTNAME", "bob")
DEFAULT_PORT = int(os.environ.get("BOB_WS_PORT", "8000"))
DEFAULT_PATH = os.environ.get("BOB_WS_PATH", "/ws")
SERVICE_TYPE = "_websocket._tcp.local."


def _gateway_ipv4():
    """Read the IPv4 default gateway from Linux's /proc/net/route."""
    try:
        with open("/proc/net/route", "r", encoding="ascii") as routes:
            next(routes, None)
            for line in routes:
                fields = line.split()
                if len(fields) < 4:
                    continue
                _, destination, gateway, flags = fields[:4]
                if destination == "00000000" and int(flags, 16) & 0x2:
                    ip = socket.inet_ntoa(struct.pack("<L", int(gateway, 16)))
                    if ip != "0.0.0.0":
                        return ip
    except (OSError, ValueError):
        pass
    return None


def local_ipv4():
    """Return the LAN IPv4 address used to reach the default gateway.

    Connecting a UDP socket only selects a route; it sends no packets. This
    avoids picking a VPN/tunnel address when the host has one.
    """
    override = os.environ.get("BOB_MDNS_ADDRESS", "").strip()
    if override:
        return override

    targets = []
    gateway = _gateway_ipv4()
    if gateway:
        targets.append((gateway, 80))
    targets.append(("8.8.8.8", 80))

    for target in targets:
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            sock.connect(target)
            address = sock.getsockname()[0]
            if address and not address.startswith("127."):
                return address
        except OSError:
            pass
        finally:
            sock.close()

    try:
        return socket.gethostbyname(socket.gethostname())
    except OSError:
        return "127.0.0.1"


class WebSocketMDNS:
    """Publish ``<hostname>.local`` pointing at the WebSocket server."""

    def __init__(self, hostname=DEFAULT_HOSTNAME, port=DEFAULT_PORT,
                 path=DEFAULT_PATH, address=None, log=None):
        self.hostname = (hostname or "bob").strip().rstrip(".").lower()
        self.port = int(port)
        self.path = path if path.startswith("/") else f"/{path}"
        self.address = address
        self._log = log if log is not None else self._default_log
        self._zeroconf = None
        self._info = None

    @staticmethod
    def _default_log(message):
        print(message, file=sys.stderr, flush=True)

    @property
    def url(self):
        return f"ws://{self.hostname}.local:{self.port}{self.path}"

    def start(self):
        """Register the mDNS records; returns True on success."""
        if self._zeroconf is not None:
            return True

        try:
            from zeroconf import ServiceInfo, Zeroconf
        except ImportError:
            self._log(
                "mDNS: zeroconf is not installed; "
                "run 'pip install zeroconf' to enable bob.local"
            )
            return False

        address = self.address or local_ipv4()
        server = f"{self.hostname}.local."
        zeroconf = None
        try:
            info = ServiceInfo(
                SERVICE_TYPE,
                f"{self.hostname}.{SERVICE_TYPE}",
                addresses=[socket.inet_aton(address)],
                port=self.port,
                properties={"path": self.path},
                server=server,
            )
            zeroconf = Zeroconf(interfaces=[address])
            zeroconf.register_service(info)
        except Exception as exc:
            self._log(
                f"mDNS: could not advertise {self.hostname}.local: {exc}"
            )
            if zeroconf is not None:
                try:
                    zeroconf.close()
                except Exception:
                    pass
            return False

        self._zeroconf = zeroconf
        self._info = info
        self._log(
            f"mDNS: {self.hostname}.local -> {address} ({self.url})"
        )
        return True

    def close(self):
        """Withdraw the mDNS records and stop the responder."""
        zeroconf, info = self._zeroconf, self._info
        self._zeroconf = self._info = None
        if zeroconf is None:
            return
        try:
            if info is not None:
                zeroconf.unregister_service(info)
        except Exception:
            pass
        try:
            zeroconf.close()
        except Exception:
            pass
