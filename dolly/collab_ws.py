"""Stage Mode collab transport: RFC 6455 WebSockets on asyncio, standard library only.

``WebSocket`` is one framed connection (either side). ``CollabWsClient`` joins a
room on the relay (``wss://host/room/<code>``) or on a LAN host
(``ws://host:port/room/<code>``) and keeps an optimistic replica of the room's
CollabDocument. ``CollabLanServer`` is the LAN/direct host: it speaks the same
collab protocol v1 as the relay (see collab_protocol), keeps the canonical
document, soft-locks and roles per room, and fans messages out to peers.
"""
from __future__ import annotations

import asyncio
import base64
import binascii
import contextlib
import hashlib
import itertools
import logging
import re
import secrets
import ssl
import struct
import time
from dataclasses import dataclass, field
from typing import Any, Callable, Iterable
from urllib.parse import urlsplit

from . import collab_protocol as cp
from .collab_crdt import CollabDocument, CrdtOp, HybridClock, SoftLockTable, lock_uid, wall_ms
from .collab_protocol import ProtocolError

log = logging.getLogger(__name__)

WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
OP_CONT, OP_TEXT, OP_BINARY, OP_CLOSE, OP_PING, OP_PONG = 0x0, 0x1, 0x2, 0x8, 0x9, 0xA
DATA_OPCODES = frozenset({OP_CONT, OP_TEXT, OP_BINARY})
CONTROL_OPCODES = frozenset({OP_CLOSE, OP_PING, OP_PONG})
MAX_HEADER_BYTES = 16 * 1024
# Frames in one fragmented message; zero-byte continuations still cost a list slot.
MAX_FRAGMENTS = 1024
USER_AGENT = "DeadlockDolly-Collab/1"
CLOSE_ABNORMAL = 1006
_ROOM_PATH = re.compile(r"^/room/([^/?#]+)/?(?:\?.*)?$")


class WebSocketError(Exception):
    pass


class HandshakeError(WebSocketError):
    pass


class ConnectionClosed(WebSocketError):
    def __init__(self, code: int = CLOSE_ABNORMAL, reason: str = ""):
        super().__init__(f"connection closed ({code}){': ' + reason if reason else ''}")
        self.code = code
        self.reason = reason


class _FrameError(WebSocketError):
    def __init__(self, close_code: int, message: str):
        super().__init__(message)
        self.close_code = close_code


class CollabError(Exception):
    """The room refused us: ``code`` is a collab_protocol E_* value."""

    def __init__(self, code: str, message: str, close_code: int | None = None):
        super().__init__(f"{code}: {message}")
        self.code = code
        self.message = message
        self.close_code = close_code


# Frames ----------------------------------------------------------------------------

def accept_key(key: str) -> str:
    return base64.b64encode(hashlib.sha1((key + WS_GUID).encode("ascii")).digest()).decode("ascii")


def _xor_mask(payload: bytes, mask: bytes) -> bytes:
    if not payload:
        return b""
    n = len(payload)
    repeated = (mask * (n // 4 + 1))[:n]
    return (int.from_bytes(payload, "big") ^ int.from_bytes(repeated, "big")).to_bytes(n, "big")


def encode_frame(opcode: int, payload: bytes, *, fin: bool = True, mask: bool = False,
                 mask_key: bytes | None = None) -> bytes:
    """One frame. Clients must mask (RFC 6455 5.3); servers must not."""
    head = bytearray([(0x80 if fin else 0) | (opcode & 0x0F)])
    mask_bit = 0x80 if mask else 0
    n = len(payload)
    if n < 126:
        head.append(mask_bit | n)
    elif n < 1 << 16:
        head.append(mask_bit | 126)
        head += struct.pack("!H", n)
    else:
        head.append(mask_bit | 127)
        head += struct.pack("!Q", n)
    if mask:
        key = mask_key if mask_key is not None else secrets.token_bytes(4)
        return bytes(head) + key + _xor_mask(payload, key)
    return bytes(head) + payload


async def read_frame(reader: asyncio.StreamReader, *, max_size: int,
                     expect_masked: bool) -> tuple[bool, int, bytes]:
    """Read one frame: (fin, opcode, unmasked payload). Raises _FrameError."""
    b0, b1 = await reader.readexactly(2)
    fin, rsv, opcode = bool(b0 & 0x80), b0 & 0x70, b0 & 0x0F
    masked, length = bool(b1 & 0x80), b1 & 0x7F
    if rsv:
        raise _FrameError(cp.CLOSE_PROTOCOL_ERROR, "reserved bits set without an extension")
    if opcode not in DATA_OPCODES and opcode not in CONTROL_OPCODES:
        raise _FrameError(cp.CLOSE_PROTOCOL_ERROR, f"unknown opcode {opcode:#x}")
    if masked != expect_masked:
        raise _FrameError(cp.CLOSE_PROTOCOL_ERROR,
                          "client frames must be masked" if expect_masked else "server frames must not be masked")
    if length == 126:
        (length,) = struct.unpack("!H", await reader.readexactly(2))
    elif length == 127:
        (length,) = struct.unpack("!Q", await reader.readexactly(8))
        if length >> 63:
            raise _FrameError(cp.CLOSE_PROTOCOL_ERROR, "frame length has the high bit set")
    if opcode in CONTROL_OPCODES and (length > 125 or not fin):
        raise _FrameError(cp.CLOSE_PROTOCOL_ERROR, "control frames must be short and unfragmented")
    if length > max_size:
        raise _FrameError(cp.CLOSE_TOO_BIG, f"frame of {length} bytes exceeds {max_size}")
    key = await reader.readexactly(4) if masked else b""
    payload = await reader.readexactly(length) if length else b""
    return fin, opcode, _xor_mask(payload, key) if masked else payload


def _close_payload(code: int, reason: str) -> bytes:
    # 125-byte control payload minus the code; never cut a character in half.
    data = reason.encode("utf-8")[:123].decode("utf-8", "ignore").encode("utf-8")
    return struct.pack("!H", code) + data


def _parse_close(payload: bytes) -> tuple[int, str]:
    if len(payload) < 2:
        return 1005, ""
    (code,) = struct.unpack("!H", payload[:2])
    return code, payload[2:].decode("utf-8", "replace")


class WebSocket:
    """One RFC 6455 connection after the handshake.

    ``recv`` returns whole messages (str for text, bytes for binary), reassembling
    fragments, answering pings and completing the close handshake. Only one task
    should call ``recv`` at a time; sends may come from any task.
    """

    def __init__(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter, *,
                 client: bool, max_size: int = cp.MAX_FRAME_BYTES):
        self.reader = reader
        self.writer = writer
        self.client = client
        self.max_size = max_size
        self.close_code: int | None = None
        self.close_reason = ""
        self._close_sent = False
        self._closed = asyncio.Event()
        self._write_lock = asyncio.Lock()
        self._reading = False
        self.last_pong = 0.0

    @property
    def closed(self) -> bool:
        return self._closed.is_set() or self._close_sent

    async def _write(self, data: bytes) -> None:
        if self._closed.is_set() or self.writer.is_closing():
            raise ConnectionClosed(self.close_code or CLOSE_ABNORMAL, self.close_reason)
        self.writer.write(data)
        try:
            await self.writer.drain()
        except (ConnectionError, OSError) as error:
            self._finish(CLOSE_ABNORMAL, str(error))
            raise ConnectionClosed(CLOSE_ABNORMAL, str(error)) from error

    def _frame(self, opcode: int, payload: bytes, fin: bool = True) -> bytes:
        return encode_frame(opcode, payload, fin=fin, mask=self.client)

    async def send_frame(self, opcode: int, payload: bytes, *, fin: bool = True) -> None:
        """Send one raw frame (for tests and for callers doing their own fragmenting)."""
        async with self._write_lock:
            if self._close_sent:
                raise ConnectionClosed(self.close_code or CLOSE_ABNORMAL, self.close_reason)
            await self._write(self._frame(opcode, payload, fin))

    async def _send_message(self, opcode: int, data: bytes, fragment_size: int | None) -> None:
        if len(data) > self.max_size:
            raise ProtocolError(cp.E_TOO_LARGE, f"message of {len(data)} bytes exceeds {self.max_size}")
        if fragment_size is None or fragment_size <= 0 or len(data) <= fragment_size:
            frames = [self._frame(opcode, data)]
        else:
            parts = [data[i:i + fragment_size] for i in range(0, len(data), fragment_size)]
            frames = [self._frame(opcode if i == 0 else OP_CONT, part, i == len(parts) - 1)
                      for i, part in enumerate(parts)]
        async with self._write_lock:
            if self._close_sent:
                raise ConnectionClosed(self.close_code or CLOSE_ABNORMAL, self.close_reason)
            await self._write(b"".join(frames))

    async def send_text(self, text: str, *, fragment_size: int | None = None) -> None:
        await self._send_message(OP_TEXT, text.encode("utf-8"), fragment_size)

    async def send_bytes(self, data: bytes, *, fragment_size: int | None = None) -> None:
        await self._send_message(OP_BINARY, bytes(data), fragment_size)

    async def ping(self, data: bytes = b"") -> None:
        await self.send_frame(OP_PING, data[:125])

    async def recv(self) -> str | bytes:
        self._reading = True
        try:
            return await self._recv()
        finally:
            self._reading = False

    async def _recv(self) -> str | bytes:
        opcode: int | None = None
        parts: list[bytes] = []
        size = 0
        while True:
            if self._closed.is_set():
                raise ConnectionClosed(self.close_code or CLOSE_ABNORMAL, self.close_reason)
            try:
                fin, op, payload = await read_frame(self.reader, max_size=self.max_size,
                                                    expect_masked=not self.client)
            except _FrameError as error:
                await self._fail(error.close_code, str(error))
            except (asyncio.IncompleteReadError, ConnectionError, OSError) as error:
                self._finish(CLOSE_ABNORMAL, "connection lost")
                raise ConnectionClosed(CLOSE_ABNORMAL, "connection lost") from error
            if op == OP_PING:
                with contextlib.suppress(ConnectionClosed):
                    await self.send_frame(OP_PONG, payload)
                continue
            if op == OP_PONG:
                self.last_pong = time.monotonic()
                continue
            if op == OP_CLOSE:
                code, reason = _parse_close(payload)
                if not self._close_sent:
                    with contextlib.suppress(ConnectionClosed):
                        await self.send_frame(OP_CLOSE, payload[:125])
                    self._close_sent = True
                self._finish(code, reason)
                raise ConnectionClosed(code, reason)
            if op == OP_CONT:
                if opcode is None:
                    await self._fail(cp.CLOSE_PROTOCOL_ERROR, "continuation without a message")
            else:
                if opcode is not None:
                    await self._fail(cp.CLOSE_PROTOCOL_ERROR, "new message inside a fragmented one")
                opcode = op
            if len(parts) >= MAX_FRAGMENTS:
                await self._fail(cp.CLOSE_TOO_BIG, f"message has more than {MAX_FRAGMENTS} fragments")
            size += len(payload)
            if size > self.max_size:
                await self._fail(cp.CLOSE_TOO_BIG, f"message exceeds {self.max_size} bytes")
            parts.append(payload)
            if not fin:
                continue
            data = b"".join(parts)
            if opcode == OP_BINARY:
                return data
            try:
                return data.decode("utf-8")
            except UnicodeDecodeError:
                await self._fail(cp.CLOSE_INVALID_DATA, "text message is not UTF-8")

    async def _fail(self, code: int, reason: str):
        # After a framing error the stream cannot be trusted: no close reply wait.
        await self.close(code, reason, timeout=0)
        raise ConnectionClosed(code, reason)

    async def close(self, code: int = cp.CLOSE_NORMAL, reason: str = "", *, timeout: float = 2.0) -> None:
        """Start (or finish) the close handshake, then drop the TCP connection."""
        if not self._close_sent and not self._closed.is_set():
            self._close_sent = True
            if self.close_code is None:
                self.close_code, self.close_reason = code, reason
            async with self._write_lock:
                with contextlib.suppress(ConnectionClosed):
                    await self._write(self._frame(OP_CLOSE, _close_payload(code, reason)))
            if timeout > 0:
                waiter = self._closed.wait() if self._reading else self._read_until_close()
                with contextlib.suppress(asyncio.TimeoutError, WebSocketError, asyncio.IncompleteReadError,
                                         ConnectionError, OSError):
                    await asyncio.wait_for(waiter, timeout)
        self._finish(self.close_code or code, self.close_reason or reason)

    async def _read_until_close(self) -> None:
        """With no reader running, read (and drop) frames until the close reply."""
        while True:
            _, opcode, _ = await read_frame(self.reader, max_size=self.max_size, expect_masked=not self.client)
            if opcode == OP_CLOSE:
                return

    def _finish(self, code: int, reason: str) -> None:
        if self.close_code is None:
            self.close_code, self.close_reason = code, reason
        self._closed.set()
        with contextlib.suppress(Exception):
            self.writer.close()

    async def wait_closed(self) -> None:
        await self._closed.wait()
        with contextlib.suppress(Exception):
            await self.writer.wait_closed()


# Handshake -------------------------------------------------------------------------

def _parse_headers(lines: list[str]) -> dict[str, str]:
    headers: dict[str, str] = {}
    for line in lines:
        name, sep, value = line.partition(":")
        if not sep:
            raise HandshakeError(f"bad header line: {line!r}")
        key = name.strip().lower()
        headers[key] = f"{headers[key]}, {value.strip()}" if key in headers else value.strip()
    return headers


async def _read_head(reader: asyncio.StreamReader) -> list[str]:
    try:
        raw = await reader.readuntil(b"\r\n\r\n")
    except asyncio.LimitOverrunError as error:
        raise HandshakeError("handshake headers too large") from error
    except asyncio.IncompleteReadError as error:
        raise HandshakeError("connection closed during the handshake") from error
    if len(raw) > MAX_HEADER_BYTES:
        raise HandshakeError("handshake headers too large")
    return raw.decode("latin-1").split("\r\n")[:-2]


def _has_token(header: str, token: str) -> bool:
    return token in (part.strip().lower() for part in header.split(","))


async def client_handshake(reader: asyncio.StreamReader, writer: asyncio.StreamWriter, *,
                           host: str, path: str, headers: dict[str, str] | None = None) -> dict[str, str]:
    key = base64.b64encode(secrets.token_bytes(16)).decode("ascii")
    lines = [f"GET {path} HTTP/1.1", f"Host: {host}", "Upgrade: websocket", "Connection: Upgrade",
             f"Sec-WebSocket-Key: {key}", "Sec-WebSocket-Version: 13", f"User-Agent: {USER_AGENT}"]
    lines += [f"{name}: {value}" for name, value in (headers or {}).items()]
    writer.write(("\r\n".join(lines) + "\r\n\r\n").encode("latin-1"))
    await writer.drain()
    head = await _read_head(reader)
    status = head[0].split(" ", 2) if head else []
    if len(status) < 2 or not status[0].startswith("HTTP/1.1"):
        raise HandshakeError(f"bad status line: {head[:1]!r}")
    if status[1] != "101":
        raise HandshakeError(f"server refused the upgrade: {' '.join(status[1:])}")
    response = _parse_headers(head[1:])
    if response.get("upgrade", "").lower() != "websocket" or not _has_token(response.get("connection", ""), "upgrade"):
        raise HandshakeError("server did not upgrade to websocket")
    if response.get("sec-websocket-accept") != accept_key(key):
        raise HandshakeError("bad Sec-WebSocket-Accept")
    return response


def _http_response(status: str, body: str = "", extra: Iterable[str] = ()) -> bytes:
    data = body.encode("utf-8")
    lines = [f"HTTP/1.1 {status}", "Content-Type: text/plain; charset=utf-8",
             f"Content-Length: {len(data)}", "Connection: close", *extra]
    return ("\r\n".join(lines) + "\r\n\r\n").encode("latin-1") + data


async def server_handshake(reader: asyncio.StreamReader, writer: asyncio.StreamWriter
                           ) -> tuple[str, dict[str, str]] | None:
    """Answer an upgrade request. Returns (path, headers), or None after an HTTP error."""
    try:
        head = await _read_head(reader)
        method, path, version = head[0].split(" ") if head and head[0].count(" ") == 2 else ("", "", "")
        headers = _parse_headers(head[1:])
    except HandshakeError as error:
        writer.write(_http_response("400 Bad Request", str(error)))
        return None
    if method != "GET" or not version.startswith("HTTP/1.1"):
        writer.write(_http_response("400 Bad Request", "expected GET over HTTP/1.1"))
        return None
    if headers.get("upgrade", "").lower() != "websocket" or not _has_token(headers.get("connection", ""), "upgrade"):
        writer.write(_http_response("426 Upgrade Required", "websocket only", ["Upgrade: websocket"]))
        return None
    if headers.get("sec-websocket-version") != "13":
        writer.write(_http_response("426 Upgrade Required", "websocket version 13 only",
                                    ["Sec-WebSocket-Version: 13"]))
        return None
    key = headers.get("sec-websocket-key", "")
    try:
        if len(base64.b64decode(key, validate=True)) != 16:
            raise ValueError
    except (ValueError, binascii.Error):
        writer.write(_http_response("400 Bad Request", "bad Sec-WebSocket-Key"))
        return None
    return path, headers


def _upgrade_response(key: str) -> bytes:
    return ("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
            f"Sec-WebSocket-Accept: {accept_key(key)}\r\n\r\n").encode("latin-1")


def room_url(base: str, code: str) -> str:
    """``wss://relay`` + ``dolly-ab3xyz`` -> ``wss://relay/room/AB3XYZ``."""
    return base.rstrip("/") + "/room/" + cp.normalize_room_code(code)


# Public ISRG Root X2 (Let's Encrypt ECDSA root, valid 2020-09-04..2040-09-17,
# SHA-256 69729b8e15a86efc177a57afb7171dfc64add28c2fca8cf1507e34453ccb1470).
# Windows's root store loads ISRG Root X2 lazily via AuthRoot CTL while keeping
# the expired 2020-2025 cross-signed intermediate in CurrentUser\CA; loading
# the self-signed root with VERIFY_X509_TRUSTED_FIRST lets OpenSSL verify
# Cloudflare workers.dev and Let's Encrypt ECDSA chains strictly on clean PCs.
_ISRG_ROOT_X2_PEM = (
    "-----BEGIN CERTIFICATE-----\n"
    "MIICGzCCAaGgAwIBAgIQQdKd0XLq7qeAwSxs6S+HUjAKBggqhkjOPQQDAzBPMQsw\n"
    "CQYDVQQGEwJVUzEpMCcGA1UEChMgSW50ZXJuZXQgU2VjdXJpdHkgUmVzZWFyY2gg\n"
    "R3JvdXAxFTATBgNVBAMTDElTUkcgUm9vdCBYMjAeFw0yMDA5MDQwMDAwMDBaFw00\n"
    "MDA5MTcxNjAwMDBaME8xCzAJBgNVBAYTAlVTMSkwJwYDVQQKEyBJbnRlcm5ldCBT\n"
    "ZWN1cml0eSBSZXNlYXJjaCBHcm91cDEVMBMGA1UEAxMMSVNSRyBSb290IFgyMHYw\n"
    "EAYHKoZIzj0CAQYFK4EEACIDYgAEzZvVn4CDCuwJSvMWSj5cz3es3mcFDR0HttwW\n"
    "+1qLFNvicWDEukWVEYmO6gbf9yoWHKS5xcUy4APgHoIYOIvXRdgKam7mAHf7AlF9\n"
    "ItgKbppbd9/w+kHsOdx1ymgHDB/qo0IwQDAOBgNVHQ8BAf8EBAMCAQYwDwYDVR0T\n"
    "AQH/BAUwAwEB/zAdBgNVHQ4EFgQUfEKWrt5LSDv6kviejM9ti6lyN5UwCgYIKoZI\n"
    "zj0EAwMDaAAwZQIwe3lORlCEwkSHRhtFcP9Ymd70/aTSVaYgLXTWNLxBo1BfASdW\n"
    "tL4ndQavEi51mI38AjEAi/V3bNTIZargCyzuFJ0nN6T5U6VR5CmD1/iQMVtCnwr1\n"
    "/q4AaOeMSQ+2b1tbFfLn\n"
    "-----END CERTIFICATE-----\n"
)


def _default_ssl_context() -> ssl.SSLContext:
    ctx = ssl.create_default_context()
    if hasattr(ssl, "VERIFY_X509_TRUSTED_FIRST"):
        ctx.verify_flags |= ssl.VERIFY_X509_TRUSTED_FIRST
    ctx.load_verify_locations(cadata=_ISRG_ROOT_X2_PEM)
    return ctx


async def connect_websocket(url: str, *, ssl_context: ssl.SSLContext | None = None,
                            max_size: int = cp.MAX_FRAME_BYTES, timeout: float = 10.0,
                            headers: dict[str, str] | None = None) -> WebSocket:
    """Open a client WebSocket to a ws:// or wss:// URL."""
    parts = urlsplit(url)
    if parts.scheme not in ("ws", "wss") or not parts.hostname:
        raise ValueError(f"not a ws:// or wss:// URL: {url!r}")
    secure = parts.scheme == "wss"
    port = parts.port or (443 if secure else 80)
    context = (ssl_context or _default_ssl_context()) if secure else None
    path = (parts.path or "/") + (f"?{parts.query}" if parts.query else "")
    host_name = f"[{parts.hostname}]" if ":" in parts.hostname else parts.hostname  # IPv6 literal
    host_header = host_name if parts.port is None else f"{host_name}:{parts.port}"

    async def _open() -> WebSocket:
        reader, writer = await asyncio.open_connection(
            parts.hostname, port, ssl=context, server_hostname=parts.hostname if secure else None,
            limit=MAX_HEADER_BYTES * 4)
        try:
            await client_handshake(reader, writer, host=host_header, path=path, headers=headers)
        except BaseException:
            writer.close()
            raise
        return WebSocket(reader, writer, client=True, max_size=max_size)

    return await asyncio.wait_for(_open(), timeout)


# Client ------------------------------------------------------------------------------

FATAL_JOIN_CODES = frozenset({cp.E_BAD_PASSCODE, cp.E_ROOM_FULL, cp.E_BAD_VERSION, cp.E_NO_ROOM,
                              cp.E_ROOM_EXISTS, cp.E_BAD_REQUEST})
HISTORY_LIMIT = 4096
PENDING_LIMIT = 512
_BARRIER_PREFIX = "b"


@dataclass
class _Request:
    """One request awaiting its barrier pong; errors before that pong are its own.

    ``replace`` marks the first piece of a replacing snapshot push; ``after``
    collects room ops that arrive while it is in flight, to merge back over
    the replaced confirmed state.
    """
    barrier: str
    kind: str
    ops: list[CrdtOp] = field(default_factory=list)
    rejected: set = field(default_factory=set)
    errors: list[dict] = field(default_factory=list)
    replace: bool = False
    after: list[CrdtOp] = field(default_factory=list)
    dropped: bool = False          # the room refused the whole message

    @property
    def accepted(self) -> list[CrdtOp]:
        return [op for op in self.ops if op.key not in self.rejected]

    @property
    def refused_whole(self) -> bool:
        return self.dropped or (bool(self.ops) and all(op.key in self.rejected for op in self.ops))


class CollabWsClient:
    """One peer in a collab room, over the relay or a LAN host.

    The client keeps two replicas: ``document`` (what the user sees, including
    optimistic local edits) and ``confirmed`` (only what the room is known to
    hold). Each request is followed by a barrier ping; when its pong arrives
    the request's surviving ops move into ``confirmed``, and keys the room
    refused in between are restored from ``confirmed``.

    Every room message is appended to ``history`` and queued for ``recv``;
    ``wait_for`` scans history from a ``mark``.
    """

    def __init__(self, url: str, room_code: str | None = None, *, name: str = "Player",
                 passcode: str | None = None, create: bool = False, map_name: str = "",
                 default_role: str | None = None, want_role: str | None = None,
                 ssl_context: ssl.SSLContext | None = None, max_size: int = cp.MAX_FRAME_BYTES,
                 ping_interval: float | None = cp.PING_INTERVAL_S, connect_timeout: float = 10.0,
                 now_ms: Callable[[], int] = wall_ms):
        self.url = room_url(url, room_code) if room_code else url
        match = _ROOM_PATH.match(urlsplit(self.url).path or "")
        if not match:
            raise ValueError(f"URL has no /room/<code>: {self.url!r}")
        self.room = cp.normalize_room_code(match.group(1))
        self.name = name
        self.passcode = passcode
        self.create = create
        self.map_name = map_name
        self.default_role = default_role
        self.want_role = want_role
        self.ssl_context = ssl_context
        self.max_size = max_size
        self.ping_interval = ping_interval
        self.connect_timeout = connect_timeout
        self._now_ms = now_ms
        self.ws: WebSocket | None = None
        self.peer_id: int | None = None
        self.role: str | None = None
        self.color: int | None = None
        self.room_map = ""
        self.peers: list[dict] = []
        self.document = CollabDocument(HybridClock(0, now_ms))
        self.confirmed = CollabDocument()
        self.locks = SoftLockTable(now_ms=now_ms)
        self.lock_info: dict = {}
        self.kicked: dict | None = None
        self.closed: tuple[int, str] | None = None
        self.history: list[dict] = []
        self._history_base = 0
        self._history_changed = asyncio.Event()
        self._queue: asyncio.Queue = asyncio.Queue()
        self._pending: list[_Request] = []
        self._barrier = 0
        # Holds each (message, barrier ping) pair together on the wire.
        self._request_lock = asyncio.Lock()
        self._tasks: list[asyncio.Task] = []

    # Connection ------------------------------------------------------------------
    @property
    def connected(self) -> bool:
        return self.ws is not None and not self.ws.closed

    @property
    def can_edit(self) -> bool:
        return self.role in cp.WRITE_ROLES

    @property
    def is_host(self) -> bool:
        return self.role == cp.ROLE_HOST

    @property
    def host_id(self) -> int | None:
        return next((p["peer_id"] for p in self.peers if p.get("role") == cp.ROLE_HOST), None)

    @property
    def pending_ops(self) -> list[CrdtOp]:
        return [op for req in self._pending for op in req.ops if op.key not in req.rejected]

    async def connect(self, *, create: bool | None = None) -> dict:
        """Open the socket, say hello and hydrate from the welcome. Returns it."""
        self.kicked = None
        self.closed = None
        ws = await connect_websocket(self.url, ssl_context=self.ssl_context, max_size=self.max_size,
                                     timeout=self.connect_timeout)
        try:
            hello: dict = {"t": cp.T_HELLO, "v": cp.PROTOCOL_VERSION, "name": self.name}
            if self.passcode:
                hello["passcode"] = self.passcode
            if self.create if create is None else create:
                hello["create"] = True
            if self.map_name:
                hello["map"] = self.map_name
            if self.default_role:
                hello["default_role"] = self.default_role
            if self.want_role:
                hello["want_role"] = self.want_role
            await ws.send_text(cp.encode_message(hello))
            welcome = await asyncio.wait_for(self._await_welcome(ws), self.connect_timeout)
        except BaseException:
            await ws.close(cp.CLOSE_NORMAL, timeout=0.2)
            raise
        self.ws = ws
        self._hydrate(welcome)
        self._record(welcome)
        self._tasks = [asyncio.create_task(self._reader(ws), name=f"collab-reader-{self.peer_id}")]
        if self.ping_interval:
            self._tasks.append(asyncio.create_task(self._keepalive(ws), name=f"collab-ping-{self.peer_id}"))
        return welcome

    async def _await_welcome(self, ws: WebSocket) -> dict:
        while True:
            try:
                raw = await ws.recv()
            except ConnectionClosed as closed:
                raise CollabError("closed", closed.reason or "room closed the connection", closed.code)
            if not isinstance(raw, str) or raw in ("pong", "ping"):
                continue
            message = cp.decode_message(raw)
            if message.get("t") == cp.T_WELCOME:
                return message
            if message.get("t") == cp.T_ERR:
                with contextlib.suppress(ConnectionClosed, asyncio.TimeoutError):
                    await asyncio.wait_for(ws.recv(), 1.0)
                raise CollabError(message.get("code", "error"), message.get("msg", ""), ws.close_code)

    def _hydrate(self, welcome: dict) -> None:
        self.peer_id = welcome["peer_id"]
        self.role = welcome.get("role")
        self.color = welcome.get("color")
        self.room_map = welcome.get("map", "")
        self.default_role = welcome.get("default_role", self.default_role)
        self.peers = list(welcome.get("peers", []))
        self.document.clock.rebind(self.peer_id)
        state = welcome.get("state") or {}
        self.confirmed = CollabDocument()
        self.confirmed.import_state(state)
        self.document.import_state(state)
        self._load_locks(welcome.get("locks", {}))

    def _load_locks(self, locks: Any) -> None:
        self.lock_info = dict(locks) if isinstance(locks, dict) else {}
        self.locks.load(self.lock_info)

    async def close(self, code: int = cp.CLOSE_NORMAL, reason: str = "") -> None:
        ws, self.ws = self.ws, None
        if ws is not None:
            await ws.close(code, reason)
        for task in self._tasks:
            task.cancel()
        for task in self._tasks:
            with contextlib.suppress(asyncio.CancelledError, Exception):
                await task
        self._tasks = []
        if self.closed is None:
            self.closed = (code, reason)

    async def reconnect(self, *, attempts: int = 5, base_delay: float = 0.25, max_delay: float = 5.0) -> dict:
        """Join the room again with backoff.

        The room gives a new peer id, so ops it never confirmed are restamped
        and sent again. Refusals retrying cannot fix (wrong passcode, full or
        missing room, kicked) raise CollabError at once.
        """
        if self.kicked is not None:
            raise CollabError("kicked", self.kicked.get("reason") or "kicked by the host", cp.CLOSE_KICKED)
        if self.ws is not None:
            await self.close(cp.CLOSE_GOING_AWAY, "reconnecting")
        rng = secrets.SystemRandom()
        unconfirmed = self.pending_ops
        old_peer_id = self.peer_id or 0
        last_error: BaseException | None = None
        for attempt in range(max(1, attempts)):
            if attempt:
                delay = min(max_delay, base_delay * (2 ** (attempt - 1)))
                await asyncio.sleep(delay * rng.uniform(0.5, 1.0))
            try:
                welcome = await self.connect(create=False)
                break
            except CollabError as error:
                if error.code in FATAL_JOIN_CODES:
                    raise
                last_error = error
            except (OSError, WebSocketError, asyncio.TimeoutError) as error:
                last_error = error
        else:
            raise ConnectionError(f"could not reconnect to {self.url}: {last_error}")
        self._pending.clear()
        # Start from the room's state, not from what we showed before the drop:
        # the host may have replaced the stage, or demoted us, while we were
        # away. Nothing has run since connect() hydrated (no await in between),
        # so later welcome chunks still merge on top of this.
        self.document.replace_state(welcome.get("state") or {})
        if unconfirmed and self.can_edit:
            # This peer's own timeline moves with its new id (``tl:<old>:*`` ->
            # ``tl:<new>:*``): the room only lets a peer write its own lane.
            ops = [CrdtOp(_rekey_timeline(op.key, old_peer_id, self.peer_id or 0), self.document.clock.now(),
                          op.value, op.deleted) for op in unconfirmed]
            self.document.apply_ops(ops)
            await self.send_ops(ops)
        return welcome

    async def _keepalive(self, ws: WebSocket) -> None:
        with contextlib.suppress(ConnectionClosed, asyncio.CancelledError):
            while not ws.closed:
                await asyncio.sleep(self.ping_interval)
                await ws.send_text("ping")

    async def _reader(self, ws: WebSocket) -> None:
        try:
            while True:
                raw = await ws.recv()
                if not isinstance(raw, str) or raw == "pong":
                    continue
                if raw == "ping":
                    await ws.send_text("pong")
                    continue
                try:
                    message = cp.decode_message(raw)
                except ProtocolError as error:
                    log.warning("collab: dropped a malformed room message: %s", error)
                    continue
                if not isinstance(message.get("t"), str):
                    continue
                self._handle(message)
                self._record(message)
        except ConnectionClosed as closed:
            self.closed = (closed.code, closed.reason)
            self._record({"t": "closed", "code": closed.code, "reason": closed.reason})
        except asyncio.CancelledError:
            pass

    def _record(self, message: dict) -> None:
        self.history.append(message)
        if len(self.history) > HISTORY_LIMIT:
            drop = len(self.history) // 2
            del self.history[:drop]
            self._history_base += drop
        self._queue.put_nowait(message)
        self._history_changed.set()

    # Incoming ---------------------------------------------------------------------
    def _handle(self, message: dict) -> None:
        t = message["t"]
        try:
            if t == cp.T_OP:
                ops = [CrdtOp.from_wire(op) for op in message.get("ops", [])]
                self.confirmed.apply_ops(ops)
                self.document.apply_ops(ops)
                self._merged_while_replacing(ops)
            elif t == cp.T_SNAPSHOT:
                state = message.get("state") or {}
                if message.get("replace") is True:
                    self.confirmed.replace_state(state)
                    self.document.replace_state(state)
                    for op in self.pending_ops:
                        self.document.apply_op(op)
                else:
                    ops = [CrdtOp.from_wire(op) for op in cp.state_to_wire_ops(state)]
                    self.confirmed.apply_ops(ops)
                    self.document.apply_ops(ops)
                    self._merged_while_replacing(ops)
            elif t == cp.T_PONG:
                self._barrier_reached(message.get("ts"))
            elif t == cp.T_ERR:
                if self._pending:
                    self._pending[0].errors.append(message)
                    self._refused(self._pending[0], message)
            elif t == cp.T_LOCKS:
                self._load_locks(message.get("locks", {}))
            elif t == cp.T_PEERS:
                self.peers = list(message.get("peers", []))
                self.default_role = message.get("default_role", self.default_role)
                for peer in self.peers:
                    if peer.get("peer_id") == self.peer_id:
                        self.role = peer.get("role", self.role)
                        self.color = peer.get("color", self.color)
            elif t == cp.T_KICKED:
                self.kicked = message
        except (ProtocolError, ValueError, TypeError) as error:
            log.warning("collab: could not apply a %s message: %s", t, error)

    def _merged_while_replacing(self, ops: list[CrdtOp]) -> None:
        for req in self._pending:
            if req.replace:
                req.after.extend(ops)

    def _barrier_reached(self, ts: Any) -> None:
        if not isinstance(ts, str) or not ts.startswith(_BARRIER_PREFIX):
            return
        index = next((i for i, req in enumerate(self._pending) if req.barrier == ts), None)
        if index is None:
            return
        done, self._pending = self._pending[:index + 1], self._pending[index + 1:]
        reached, skipped = done[-1], done[:-1]
        # The room answers every JSON ping in order, so a pong that overtakes
        # earlier barriers means those pings never arrived (a rate limiter
        # dropped them, say), and maybe their requests too. Nothing proves the
        # room kept them: roll them back. Errors that came in meanwhile were
        # pinned on the oldest request and may belong to this one, so then
        # this one is rolled back as well.
        if skipped and any(req.errors for req in skipped):
            rollback, commit = done, []
        else:
            rollback, commit = skipped, [reached]
        if skipped:
            log.warning("collab: %d request(s) were never confirmed by the room; rolling them back",
                        len(rollback))
        for req in commit:
            accepted = req.accepted
            if req.replace and not req.refused_whole:
                # The room now holds exactly this piece plus what it merged since.
                self.confirmed.replace_state({op.key: op.to_entry() for op in accepted})
                self.confirmed.apply_ops(req.after)
            else:
                self.confirmed.apply_ops(accepted)
            self.document.apply_ops(accepted)
        for req in rollback:
            req.rejected |= {op.key for op in req.ops}
        if any(req.replace for req in rollback):
            self._restore_all()
            return
        keys = {op.key for req in rollback for op in req.ops}
        self._restore_keys(keys, None)

    def _restore_all(self) -> None:
        """Show the room's state again, plus the edits still in flight."""
        self.document.replace_state(self.confirmed.export_state())
        self.document.apply_ops(self.pending_ops)

    def _restore_keys(self, keys: Iterable[str], req: _Request | None) -> None:
        for key in keys:
            self.document.restore_entry(key, self.confirmed.entry(key))
            # Later edits of the key still in flight stay visible.
            for other in self._pending:
                if other is not req:
                    self.document.apply_ops(op for op in other.ops if op.key == key and key not in other.rejected)

    def _refused(self, req: _Request, err: dict) -> None:
        code = err.get("code")
        own = {op.key for op in req.ops}
        if isinstance(err.get("keys"), list):
            refused = {k for k in err["keys"] if isinstance(k, str)} & own
        elif code == cp.E_LOCKED and isinstance(err.get("uids"), list):
            uids = {cp.parse_uid(u) for u in err["uids"]}
            refused = {op.key for op in req.ops if cp.lock_uid_for_key(op.key) in uids}
        elif code == cp.E_STATE_FULL and not req.replace:
            # An older room names no keys: only keys it did not hold were refused.
            refused = {op.key for op in req.ops if self.confirmed.entry(op.key) is None}
        else:  # read_only, rate_limited, too_large, not_host: the whole message was dropped
            refused = own
            req.dropped = True
        refused -= req.rejected
        req.rejected |= refused
        if req.replace and req.refused_whole:
            self._restore_all()
        elif refused:
            self._restore_keys(refused, req)

    # Waiting ----------------------------------------------------------------------
    def mark(self) -> int:
        return self._history_base + len(self.history)

    async def recv(self, timeout: float | None = None) -> dict:
        return await asyncio.wait_for(self._queue.get(), timeout)

    async def wait_for(self, predicate: Callable[[dict], bool] | str, *, since: int = 0,
                       timeout: float = 5.0) -> dict:
        """First message in history at or after ``since`` matching ``predicate``
        (a callable, or a message type)."""
        if isinstance(predicate, str):
            kind = predicate
            predicate = lambda m: m.get("t") == kind  # noqa: E731
        loop = asyncio.get_running_loop()
        deadline = loop.time() + timeout
        index = since
        while True:
            for i in range(max(index - self._history_base, 0), len(self.history)):
                if predicate(self.history[i]):
                    return self.history[i]
            index = self.mark()
            remaining = deadline - loop.time()
            if remaining <= 0:
                raise asyncio.TimeoutError(f"no matching message within {timeout}s")
            self._history_changed.clear()
            with contextlib.suppress(asyncio.TimeoutError):
                await asyncio.wait_for(self._history_changed.wait(), remaining)

    async def settled(self, timeout: float = 5.0) -> None:
        """Wait until the room has answered every request sent so far."""
        loop = asyncio.get_running_loop()
        deadline = loop.time() + timeout
        while self._pending:
            if loop.time() > deadline:
                raise asyncio.TimeoutError("room did not answer every request")
            self._history_changed.clear()
            with contextlib.suppress(asyncio.TimeoutError):
                await asyncio.wait_for(self._history_changed.wait(), max(deadline - loop.time(), 0.001))

    # Outgoing ---------------------------------------------------------------------
    async def send(self, message: dict) -> None:
        """Send one message as is (no barrier)."""
        if self.ws is None:
            raise ConnectionClosed(CLOSE_ABNORMAL, "not connected")
        await self.ws.send_text(cp.encode_message(message, limit=self.max_size))

    async def request(self, message: dict, ops: list[CrdtOp] | None = None, *,
                      replace: bool = False) -> _Request:
        """Send a message followed by its barrier ping and track the answer.

        Concurrent callers are serialized so no other message lands between a
        message and its barrier on the wire.
        """
        async with self._request_lock:
            self._barrier += 1
            req = _Request(f"{_BARRIER_PREFIX}{self._barrier}", message["t"], list(ops or ()), replace=replace)
            self._pending.append(req)
            while len(self._pending) > PENDING_LIMIT:
                self._pending.pop(0)
            await self.send(message)
            await self.send({"t": cp.T_PING, "ts": req.barrier})
        return req

    async def send_ops(self, ops: Iterable[CrdtOp]) -> list[_Request]:
        """Send ops as one or more op messages, each tracked until confirmed."""
        ops = list(ops)
        requests = []
        for chunk in cp.chunk_wire_ops([op.to_wire() for op in ops]):
            requests.append(await self.request({"t": cp.T_OP, "ops": chunk},
                                               [CrdtOp.from_wire(op) for op in chunk]))
        return requests

    def _require_edit(self) -> None:
        if not self.can_edit:
            raise PermissionError("this peer is a viewer and cannot edit the stage")

    async def edit(self, key: str, value: Any) -> CrdtOp:
        self._require_edit()
        op = self.document.local_set(key, value)
        await self.send_ops([op])
        return op

    async def delete(self, key: str) -> CrdtOp:
        self._require_edit()
        op = self.document.local_delete(key)
        await self.send_ops([op])
        return op

    async def update_stage(self, new_state: dict) -> list[CrdtOp]:
        """Diff our replica against ``new_state`` (flat or grouped) and send the ops."""
        self._require_edit()
        ops = self.document.local_update(new_state)
        if ops:
            await self.send_ops(ops)
        return ops

    async def push_snapshot(self, *, replace: bool = False) -> int:
        """Send the whole replica (host, or into an empty room). Returns message count."""
        pieces = cp.chunk_state(self.document.export_state())
        for i, piece in enumerate(pieces):
            # Only a host's push replaces; the room merges anyone else's.
            first_replace = replace and i == 0 and self.is_host
            await self.request({"t": cp.T_SNAPSHOT_PUSH, "state": piece,
                                **({"replace": True} if replace and i == 0 else {})},
                               [CrdtOp.from_wire(op) for op in cp.state_to_wire_ops(piece)],
                               replace=first_replace)
        return len(pieces)

    async def presence(self, *, pose: Any = None, selected_uid: int = 0, dragging_uid: int = 0,
                       follow_peer_id: int = 0, activity: str | None = None,
                       playhead_s: float | None = None, duration_s: float | None = None,
                       playing: bool | None = None, loop: bool | None = None,
                       clean_view: bool | None = None, name: str | None = None) -> None:
        """Ephemeral state. A held lock on ``dragging_uid`` is renewed by the room.

        The optional live Anim playback (``playhead_s``, ``duration_s``,
        ``playing``, ``loop``, ``clean_view``) and a live rename (``name``) go
        out only when given.
        """
        message = {"t": cp.T_PRESENCE, "pose": pose, "selected_uid": selected_uid,
                   "dragging_uid": dragging_uid, "follow_peer_id": follow_peer_id}
        if activity is not None:
            message["activity"] = activity
        for key, seconds in (("playhead_s", playhead_s), ("duration_s", duration_s)):
            value = cp.clamp_seconds(seconds)
            if value is not None:
                message[key] = value
        if playing is not None:
            message["playing"] = bool(playing)
        if loop is not None:
            message["loop"] = bool(loop)
        if clean_view is not None:
            message["clean_view"] = bool(clean_view)
        if name is not None:
            clean = cp.clamp_string(name, cp.MAX_NAME_CHARS)
            if clean:
                message["name"] = clean
        await self.send(message)

    async def lock(self, target: Any) -> _Request:
        """Acquire (or renew) the lock on a uid or ``scene:``/``rig:`` key. A host takes it over."""
        return await self.request({"t": cp.T_LOCK, "action": "acquire", "uid": lock_uid(target)})

    async def unlock(self, target: Any) -> _Request:
        return await self.request({"t": cp.T_LOCK, "action": "release", "uid": lock_uid(target)})

    async def set_role(self, peer_id: int, role: str) -> _Request:
        return await self.request({"t": cp.T_ROLE, "target_peer_id": peer_id, "role": role})

    async def workshop(self, default_role: str, *, apply_to_existing: bool = False) -> _Request:
        return await self.request({"t": cp.T_WORKSHOP, "default_role": default_role,
                                   "apply_to_existing": apply_to_existing})

    async def kick(self, peer_id: int, reason: str = "") -> _Request:
        return await self.request({"t": cp.T_KICK, "target_peer_id": peer_id, "reason": reason})

    async def summon(self, pose: Any) -> _Request:
        return await self.request({"t": cp.T_SUMMON, "pose": pose})

    async def ping(self) -> None:
        await self.send({"t": cp.T_PING, "ts": self._now_ms()})

    async def __aenter__(self) -> "CollabWsClient":
        await self.connect()
        return self

    async def __aexit__(self, *exc) -> None:
        await self.close()


# LAN host ------------------------------------------------------------------------------

_CLOSE = object()


@dataclass(eq=False)
class _Peer:
    ws: WebSocket
    queue: asyncio.Queue
    peer_id: int = 0
    name: str = ""
    role: str = cp.ROLE_VIEWER
    color: int = 0
    selected_uid: int = 0
    dragging_uid: int = 0
    follow_peer_id: int = 0
    activity: str = ""
    joined: bool = False
    gone: bool = False
    writer_task: asyncio.Task | None = None
    presence_sent: float = 0.0
    presence_pending: dict | None = None
    presence_timer: asyncio.TimerHandle | None = None
    opened: float = 0.0            # loop time the socket was accepted
    seq: int = 0                   # accept order (loop time is coarse on Windows)
    tokens: float = 0.0            # rate-limit bucket
    tokens_at: float = 0.0
    dropped: int = 0               # messages dropped in a row by the rate limit

    def info(self) -> dict:
        return {"peer_id": self.peer_id, "name": self.name, "role": self.role, "color": self.color,
                "selected_uid": self.selected_uid, "dragging_uid": self.dragging_uid,
                "follow_peer_id": self.follow_peer_id, "activity": self.activity}


def _rekey_timeline(key: str, old_peer_id: int, new_peer_id: int) -> str:
    """``tl:<old>:rest`` -> ``tl:<new>:rest``; every other key as it is."""
    if old_peer_id and new_peer_id and old_peer_id != new_peer_id and cp.timeline_owner(key) == old_peer_id:
        return f"{cp.TIMELINE_NAMESPACE}:{new_peer_id}:{key.split(':', 2)[2]}"
    return key


def _op_bytes(op: CrdtOp) -> int:
    """What one key costs against the room's state budget."""
    return len(op.key.encode("utf-8")) + cp.encoded_size(op.to_entry())


class _Room:
    def __init__(self, code: str, server: "CollabLanServer"):
        self.code = code
        self.doc = CollabDocument()
        self.sizes: dict[str, int] = {}
        self.state_bytes = 0
        self.locks = SoftLockTable(server.lock_ttl_ms, server.now_ms)
        self.sockets: set[_Peer] = set()
        self.map = ""
        self.default_role = cp.ROLE_EDITOR
        self.salt = ""
        self.passcode_hash = ""
        self.next_peer_id = 1
        self.exists = False            # created by a host and not yet cleaned up
        self.cleanup: asyncio.TimerHandle | None = None
        self.locks_sent: list = []

    def peers(self) -> list[_Peer]:
        """Joined, live peers by peer id."""
        return sorted((p for p in self.sockets if p.joined and not p.gone), key=lambda p: p.peer_id)

    def find(self, peer_id: int) -> _Peer | None:
        return next((p for p in self.peers() if p.peer_id == peer_id), None) if peer_id else None

    def peers_message(self) -> dict:
        return {"t": cp.T_PEERS, "default_role": self.default_role, "peers": [p.info() for p in self.peers()]}

    def lock_map(self) -> dict:
        def describe(peer_id: int) -> dict:
            peer = self.find(peer_id)
            return {"name": peer.name, "color": peer.color} if peer else {"name": "", "color": 0}
        return self.locks.snapshot(describe)

    def locks_message(self) -> dict:
        locks = self.lock_map()
        self.locks_sent = sorted((uid, info["peer_id"]) for uid, info in locks.items())
        return {"t": cp.T_LOCKS, "locks": locks}

    def fits(self, op: CrdtOp) -> bool:
        """Whether the state stays within the key and byte limits with ``op`` in it."""
        held = self.sizes.get(op.key)
        if held is None and len(self.sizes) >= cp.MAX_STATE_KEYS:
            return False
        return self.state_bytes - (held or 0) + _op_bytes(op) <= cp.MAX_STATE_BYTES

    def apply(self, op: CrdtOp) -> bool:
        """Merge one op, keeping the size accounting. True iff it won."""
        if not self.doc.apply_op(op):
            return False
        size = _op_bytes(op)
        self.state_bytes += size - self.sizes.get(op.key, 0)
        self.sizes[op.key] = size
        return True

    def reset(self, ops: Iterable[CrdtOp] = ()) -> None:
        """Make the state exactly ``ops`` (a new room or a replacing snapshot)."""
        self.doc.replace_state({})
        self.sizes = {}
        self.state_bytes = 0
        for op in ops:
            self.apply(op)


class CollabLanServer:
    """LAN / direct host for collab rooms at ``ws://<host>:<port>/room/<code>``.

    Room rules follow the relay: a ``hello`` with ``create`` opens the room
    (or reclaims an empty one with the same passcode) and makes its sender
    host; others join with the room's default role. When the host leaves, the
    first editor (else the first peer) becomes host. An empty room keeps its
    state for ``idle_cleanup_s``.
    """

    def __init__(self, host: str = "0.0.0.0", port: int = cp.DEFAULT_LAN_PORT, *,
                 ssl_context: ssl.SSLContext | None = None, max_peers: int = cp.MAX_PEERS,
                 lock_ttl_ms: int = cp.LOCK_TTL_MS, now_ms: Callable[[], int] = wall_ms,
                 presence_interval: float = cp.PRESENCE_MIN_INTERVAL_S,
                 handshake_timeout: float = 10.0, hello_timeout: float = 60.0,
                 sweep_interval: float = 1.0, idle_cleanup_s: float = cp.IDLE_CLEANUP_S,
                 max_size: int = cp.MAX_FRAME_BYTES, queue_limit: int = 2048,
                 rate_capacity: float = cp.RATE_BUCKET_CAPACITY, rate_refill: float = cp.RATE_REFILL_PER_SEC,
                 rate_max_dropped: int = cp.RATE_MAX_DROPPED):
        self.host = host
        self.port = port
        self.ssl_context = ssl_context
        self.max_peers = max_peers
        self.max_sockets = max_peers + 4
        self.lock_ttl_ms = lock_ttl_ms
        self.now_ms = now_ms
        self.presence_interval = presence_interval
        self.handshake_timeout = handshake_timeout
        self.hello_timeout = hello_timeout
        self.sweep_interval = sweep_interval
        self.idle_cleanup_s = idle_cleanup_s
        self.max_size = max_size
        self.queue_limit = queue_limit
        self.rate_capacity = rate_capacity
        self.rate_refill = rate_refill
        self.rate_max_dropped = rate_max_dropped
        self.rooms: dict[str, _Room] = {}
        self._server: asyncio.base_events.Server | None = None
        self._sweeper: asyncio.Task | None = None
        self._connections: set[asyncio.Task] = set()
        self._accepted = itertools.count(1)

    @property
    def url(self) -> str:
        scheme = "wss" if self.ssl_context else "ws"
        host = "127.0.0.1" if self.host in ("0.0.0.0", "", None) else self.host
        if host == "::":
            host = "::1"
        if ":" in host:
            host = f"[{host}]"  # IPv6 literal
        return f"{scheme}://{host}:{self.port}"

    def room_url(self, code: str) -> str:
        return room_url(self.url, code)

    async def start(self) -> "CollabLanServer":
        self._server = await asyncio.start_server(self._accept, self.host, self.port, ssl=self.ssl_context,
                                                  limit=MAX_HEADER_BYTES * 4)
        self.port = self._server.sockets[0].getsockname()[1]
        self._sweeper = asyncio.create_task(self._sweep(), name="collab-lock-sweep")
        return self

    async def stop(self) -> None:
        if self._server is not None:
            self._server.close()
        if self._sweeper is not None:
            self._sweeper.cancel()
            with contextlib.suppress(asyncio.CancelledError):
                await self._sweeper
        for room in list(self.rooms.values()):
            if room.cleanup is not None:
                room.cleanup.cancel()
            for peer in list(room.sockets):
                self._enqueue_close(peer, cp.CLOSE_GOING_AWAY, "host stopped")
        if self._connections:
            await asyncio.wait(self._connections, timeout=3.0)
        for task in list(self._connections):
            task.cancel()
        if self._server is not None:
            with contextlib.suppress(Exception):
                await self._server.wait_closed()
            self._server = None

    async def __aenter__(self) -> "CollabLanServer":
        return await self.start()

    async def __aexit__(self, *exc) -> None:
        await self.stop()

    # Connections -------------------------------------------------------------------
    async def _accept(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        task = asyncio.current_task()
        self._connections.add(task)
        try:
            await self._serve(reader, writer)
        except Exception:
            log.exception("collab host: connection failed")
        finally:
            self._connections.discard(task)
            with contextlib.suppress(Exception):
                writer.close()

    async def _serve(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        loop = asyncio.get_running_loop()
        opened, seq = loop.time(), next(self._accepted)  # the hello deadline runs from the TCP accept
        try:
            request = await asyncio.wait_for(server_handshake(reader, writer), self.handshake_timeout)
        except asyncio.TimeoutError:
            return
        if request is None:
            with contextlib.suppress(Exception):
                await writer.drain()
            return
        path, headers = request
        match = _ROOM_PATH.match(path)
        code = None
        if match:
            with contextlib.suppress(ValueError):
                code = cp.normalize_room_code(match.group(1))
        if code is None:
            writer.write(_http_response("404 Not Found", "no such room path; use /room/<code>"))
            await writer.drain()
            return
        room = self.rooms.get(code) or self.rooms.setdefault(code, _Room(code, self))
        if len(room.sockets) >= self.max_sockets and not self._evict_unjoined(room):
            writer.write(_http_response("503 Service Unavailable", "Room is busy"))
            await writer.drain()
            return
        writer.write(_upgrade_response(headers["sec-websocket-key"]))
        await writer.drain()
        ws = WebSocket(reader, writer, client=False, max_size=self.max_size)
        peer = _Peer(ws, asyncio.Queue(self.queue_limit), opened=opened, seq=seq, tokens=float(self.rate_capacity),
                     tokens_at=time.monotonic())
        peer.writer_task = asyncio.create_task(self._writer(peer), name="collab-host-writer")
        room.sockets.add(peer)
        # One absolute deadline for the hello: pings and junk do not extend it.
        hello_deadline = peer.opened + self.hello_timeout
        try:
            while True:
                timeout = None if peer.joined else max(hello_deadline - loop.time(), 0.0)
                raw = await asyncio.wait_for(ws.recv(), timeout)
                if peer.gone:
                    break
                if raw == "ping":
                    self._send_raw(peer, "pong", force=True)
                elif not isinstance(raw, str):
                    self._send(peer, cp.error_message(cp.E_BAD_FRAME, "Binary frames are not supported"))
                else:
                    self._dispatch(room, peer, raw)
                if peer.gone:
                    await self._drain_writer(peer)
                    return
        except (ConnectionClosed, asyncio.TimeoutError):
            pass
        finally:
            self._depart(room, peer)
            room.sockets.discard(peer)
            self._forget_if_unused(room)
            await self._drain_writer(peer)

    def _evict_unjoined(self, room: _Room) -> bool:
        """Close the oldest socket still saying hello, so squatters cannot fill
        the room's sockets. False when every socket has joined."""
        waiting = [p for p in room.sockets if not p.joined and not p.gone]
        if not waiting:
            return False
        oldest = min(waiting, key=lambda p: p.seq)
        oldest.gone = True
        room.sockets.discard(oldest)
        self._enqueue_close(oldest, cp.CLOSE_POLICY, "hello timeout")
        return True

    def _take_token(self, room: _Room, peer: _Peer) -> bool:
        """Per-socket token bucket, as the relay's. False drops the message."""
        now = time.monotonic()
        peer.tokens = min(self.rate_capacity, peer.tokens + (now - peer.tokens_at) * self.rate_refill)
        peer.tokens_at = now
        if peer.tokens >= 1:
            peer.tokens -= 1
            peer.dropped = 0
            return True
        peer.dropped += 1
        if peer.dropped == 1:
            self._send(peer, cp.error_message(cp.E_RATE_LIMITED, "Too many messages; slow down"))
        if peer.dropped >= self.rate_max_dropped:
            self._force_close(room, peer, cp.CLOSE_RATE_LIMITED, "rate_limited")
        return False

    # Outbound ------------------------------------------------------------------------
    async def _writer(self, peer: _Peer) -> None:
        try:
            while True:
                item = await peer.queue.get()
                if isinstance(item, tuple) and item and item[0] is _CLOSE:
                    await peer.ws.close(item[1], item[2], timeout=1.0)
                    return
                await peer.ws.send_text(item)
        except (ConnectionClosed, ProtocolError, asyncio.CancelledError):
            pass

    async def _drain_writer(self, peer: _Peer) -> None:
        self._enqueue_close(peer, cp.CLOSE_NORMAL, "")
        if peer.writer_task is not None:
            with contextlib.suppress(asyncio.TimeoutError, asyncio.CancelledError):
                await asyncio.wait_for(asyncio.shield(peer.writer_task), 2.0)
            if not peer.writer_task.done():
                peer.writer_task.cancel()
        if not peer.ws.closed:
            await peer.ws.close(cp.CLOSE_NORMAL, timeout=0.5)

    def _send_raw(self, peer: _Peer, text: str, *, force: bool = False) -> None:
        if peer.gone and not force:
            return
        try:
            peer.queue.put_nowait(text)
        except asyncio.QueueFull:
            log.warning("collab host: peer %s is not reading; dropping it", peer.peer_id)
            peer.ws.writer.close()

    def _send(self, peer: _Peer, message: dict, *, force: bool = False) -> None:
        try:
            text = cp.encode_message(message, limit=self.max_size)
        except ProtocolError as error:
            log.warning("collab host: not sending %s to %s: %s", message.get("t"), peer.peer_id, error)
            return
        self._send_raw(peer, text, force=force)

    def _enqueue_close(self, peer: _Peer, code: int, reason: str) -> None:
        with contextlib.suppress(asyncio.QueueFull):
            peer.queue.put_nowait((_CLOSE, code, reason))

    def _broadcast(self, room: _Room, message: dict, *, exclude: _Peer | None = None) -> None:
        try:
            text = cp.encode_message(message, limit=self.max_size)
        except ProtocolError as error:
            log.warning("collab host: not broadcasting %s: %s", message.get("t"), error)
            return
        for peer in room.peers():
            if peer is not exclude:
                self._send_raw(peer, text)

    def _send_state(self, room: _Room, kind: str, state: dict, *, to: _Peer | None = None,
                    exclude: _Peer | None = None, replace: bool = False) -> None:
        """A state too large for one message goes out as several merges."""
        for i, piece in enumerate(cp.chunk_state(state)):
            message = {"t": kind, "state": piece, **({"replace": True} if replace and i == 0 else {})}
            if to is not None:
                self._send(to, message)
            else:
                self._broadcast(room, message, exclude=exclude)

    async def _sweep(self) -> None:
        while True:
            await asyncio.sleep(self.sweep_interval)
            for room in list(self.rooms.values()):
                self._sync_locks(room)

    def _sync_locks(self, room: _Room) -> None:
        current = sorted((uid, info["peer_id"]) for uid, info in room.lock_map().items())
        if current != room.locks_sent:
            self._broadcast(room, room.locks_message())

    def _forget_if_unused(self, room: _Room) -> None:
        if not room.sockets and not room.exists and self.rooms.get(room.code) is room:
            del self.rooms[room.code]

    def _idle_cleanup(self, room: _Room) -> None:
        room.cleanup = None
        if room.peers():
            return
        room.exists = False
        room.reset()
        room.locks = SoftLockTable(self.lock_ttl_ms, self.now_ms)
        self._forget_if_unused(room)

    # Messages ------------------------------------------------------------------------
    def _dispatch(self, room: _Room, peer: _Peer, raw: str) -> None:
        if peer.gone or not self._take_token(room, peer):
            return
        try:
            message = cp.decode_message(raw)
        except ProtocolError as error:
            self._send(peer, cp.error_message(error.code, str(error)))
            if error.code == cp.E_TOO_LARGE:
                self._force_close(room, peer, cp.CLOSE_TOO_BIG, "too_large")
            return
        t = message.get("t")
        if t == cp.T_PING:
            self._send(peer, {"t": cp.T_PONG, "ts": message.get("ts")})
            return
        if t == cp.T_HELLO:
            if peer.joined:
                self._send(peer, cp.error_message(cp.E_ALREADY_JOINED, "Already joined"))
            else:
                self._on_hello(room, peer, message)
            return
        if not peer.joined:
            self._send(peer, cp.error_message(cp.E_NOT_JOINED, "Send hello first"))
            return
        handler = getattr(self, f"_on_{t}", None) if t in _HANDLED else None
        if handler is None:
            self._send(peer, cp.error_message(cp.E_BAD_REQUEST, f"Unknown frame type: {t}"))
            return
        if t in cp.HOST_ONLY_TYPES and peer.role != cp.ROLE_HOST:
            self._send(peer, cp.error_message(cp.E_NOT_HOST, "Only the host can do that"))
            return
        try:
            handler(room, peer, message)
        except (ProtocolError, ValueError, TypeError) as error:
            self._send(peer, cp.error_message(cp.E_BAD_REQUEST, str(error)))

    def _reject(self, peer: _Peer, code: str, msg: str, close_code: int) -> None:
        self._send(peer, cp.error_message(code, msg))
        peer.gone = True
        self._enqueue_close(peer, close_code, code)

    def _on_hello(self, room: _Room, peer: _Peer, msg: dict) -> None:
        version = msg.get("v", cp.PROTOCOL_VERSION)
        if type(version) is not int or version != cp.PROTOCOL_VERSION:  # True == 1, but is no version
            self._reject(peer, cp.E_BAD_VERSION,
                         f"Unsupported protocol version (room speaks v{cp.PROTOCOL_VERSION})", cp.CLOSE_BAD_REQUEST)
            return
        passcode = msg["passcode"][:cp.MAX_PASSCODE_CHARS] if isinstance(msg.get("passcode"), str) else ""
        name = cp.clamp_string(msg.get("name"), cp.MAX_NAME_CHARS)
        map_name = cp.clamp_string(msg.get("map"), cp.MAX_MAP_CHARS)
        default_role = msg.get("default_role") if msg.get("default_role") in cp.ASSIGNABLE_ROLES else None
        live = room.peers()

        if msg.get("create") is True:
            if live:
                self._reject(peer, cp.E_ROOM_EXISTS, "A room with this code is already active",
                             cp.CLOSE_ROOM_EXISTS)
                return
            if room.exists and cp.verify_passcode(passcode, room.salt, room.passcode_hash):
                # The previous host coming back to an idle room: keep its state.
                if map_name:
                    room.map = map_name
                if default_role:
                    room.default_role = default_role
            else:
                room.reset()
                room.locks = SoftLockTable(self.lock_ttl_ms, self.now_ms)
                room.map = map_name
                room.default_role = default_role or cp.ROLE_EDITOR
                room.salt = cp.new_salt() if passcode else ""
                room.passcode_hash = cp.hash_passcode(passcode, room.salt) if passcode else ""
                room.next_peer_id = 1
                room.exists = True
            self._admit(room, peer, name, cp.ROLE_HOST)
            return

        if not room.exists:
            self._reject(peer, cp.E_NO_ROOM, "No room with this code", cp.CLOSE_NO_ROOM)
            return
        if not cp.verify_passcode(passcode, room.salt, room.passcode_hash):
            self._reject(peer, cp.E_BAD_PASSCODE, "Wrong passcode", cp.CLOSE_BAD_PASSCODE)
            return
        if len(live) >= self.max_peers:
            self._reject(peer, cp.E_ROOM_FULL, f"Room is full ({self.max_peers} peers)", cp.CLOSE_ROOM_FULL)
            return
        if not live:
            role = cp.ROLE_HOST  # nobody left to own the room
        elif msg.get("want_role") == cp.ROLE_VIEWER:
            role = cp.ROLE_VIEWER
        else:
            role = room.default_role
        self._admit(room, peer, name, role)

    def _admit(self, room: _Room, peer: _Peer, name: str, role: str) -> None:
        live = room.peers()
        peer_id = room.next_peer_id
        room.next_peer_id += 1
        used = {p.color for p in live}
        color = next((c for c in cp.PEER_COLORS if c not in used), cp.peer_color(peer_id - 1))
        peer.peer_id, peer.name, peer.role, peer.color = peer_id, name or f"Peer {peer_id}", role, color
        peer.activity = "Idle"
        peer.joined = True
        if room.cleanup is not None:
            room.cleanup.cancel()
            room.cleanup = None
        pieces = cp.chunk_state(room.doc.export_state())
        self._send(peer, {
            "t": cp.T_WELCOME, "v": cp.PROTOCOL_VERSION, "room": room.code, "peer_id": peer_id,
            "role": role, "color": color, "map": room.map, "default_role": room.default_role,
            "peers": [p.info() for p in room.peers()], "locks": room.lock_map(), "state": pieces[0],
        })
        for piece in pieces[1:]:
            self._send(peer, {"t": cp.T_SNAPSHOT, "state": piece})
        self._broadcast(room, room.peers_message(), exclude=peer)

    def _force_close(self, room: _Room, peer: _Peer, code: int, reason: str) -> None:
        """Room-initiated close: departure bookkeeping now, then the close frame."""
        self._depart(room, peer)
        self._enqueue_close(peer, code, reason)

    def _depart(self, room: _Room, peer: _Peer) -> None:
        if peer.gone and not peer.joined:
            return
        was_joined, peer.joined, peer.gone = peer.joined, False, True
        if peer.presence_timer is not None:
            peer.presence_timer.cancel()
            peer.presence_timer = None
        if not was_joined:
            return
        room.locks.release_all_for_peer(peer.peer_id)
        remaining = room.peers()
        if not remaining:
            room.cleanup = asyncio.get_running_loop().call_later(self.idle_cleanup_s, self._idle_cleanup, room)
            return
        if peer.role == cp.ROLE_HOST and not any(p.role == cp.ROLE_HOST for p in remaining):
            editors = [p for p in remaining if p.role == cp.ROLE_EDITOR]
            (editors or remaining)[0].role = cp.ROLE_HOST
        self._broadcast(room, room.peers_message())
        self._broadcast(room, room.locks_message())

    def _op_refusal(self, room: _Room, peer: _Peer, op: CrdtOp, now: int) -> str | None:
        if op.hlc.peer_id != peer.peer_id:
            return cp.E_BAD_REQUEST
        if op.hlc.ts_ms > now + cp.MAX_CLOCK_SKEW_MS:
            return cp.E_BAD_REQUEST
        return None

    def _state_full(self, peer: _Peer, keys: list[str] | None = None) -> None:
        extra = {"keys": keys} if keys is not None else {}
        self._send(peer, cp.error_message(
            cp.E_STATE_FULL, f"Room state is limited to {cp.MAX_STATE_KEYS} keys and "
            f"{cp.MAX_STATE_BYTES // (1024 * 1024)} MiB", **extra))

    def _locked_uid(self, room: _Room, peer: _Peer, op: CrdtOp) -> int:
        """The uid when ``op`` targets an object another peer holds (the host edits through)."""
        uid = cp.lock_uid_for_key(op.key)
        if uid and peer.role != cp.ROLE_HOST and room.locks.is_locked_by_other(uid, peer.peer_id):
            return uid
        return 0

    def _pose_ok(self, peer: _Peer, pose: Any) -> bool:
        try:
            ok = cp.encoded_size(pose) <= cp.MAX_POSE_BYTES
        except (TypeError, ValueError):
            ok = False
        if not ok:
            self._send(peer, cp.error_message(cp.E_TOO_LARGE, f"pose exceeds {cp.MAX_POSE_BYTES} bytes"))
        return ok

    def _on_op(self, room: _Room, peer: _Peer, msg: dict) -> None:
        if peer.role == cp.ROLE_VIEWER:
            self._send(peer, cp.error_message(cp.E_READ_ONLY, "Viewers cannot edit"))
            return
        if not isinstance(msg.get("ops"), list):
            self._send(peer, cp.error_message(cp.E_BAD_REQUEST, "op.ops must be an array"))
            return
        now = self.now_ms()
        accepted: list[CrdtOp] = []
        locked: set[int] = set()
        bad: list[str] = []
        full_keys: list[str] = []
        for raw in msg["ops"]:
            try:
                op = CrdtOp.from_wire(raw)
            except (ProtocolError, ValueError, TypeError):
                continue  # the relay drops malformed ops silently
            if not cp.may_write_key(op.key, peer.peer_id, peer.role):
                bad.append(op.key)   # another peer's timeline (the relay's guard)
                continue
            uid = self._locked_uid(room, peer, op)
            if uid:
                locked.add(uid)
                continue
            if self._op_refusal(room, peer, op, now):
                bad.append(op.key)
                continue
            if not op.beats(room.doc.entry(op.key)):
                continue  # stale: the room already holds something newer
            if not room.fits(op):
                full_keys.append(op.key)
                continue
            if room.apply(op):
                accepted.append(op)
        if accepted:
            for chunk in cp.chunk_wire_ops([op.to_wire() for op in accepted]):
                self._broadcast(room, {"t": cp.T_OP, "from": peer.peer_id, "ops": chunk}, exclude=peer)
        if locked:
            self._send(peer, cp.error_message(cp.E_LOCKED, "Some ops target objects locked by another peer",
                                              uids=sorted(locked)))
        if bad:
            self._send(peer, cp.error_message(cp.E_BAD_REQUEST, "Ops must carry the sender's peer id "
                                              "and a current clock", keys=bad))
        if full_keys:
            self._state_full(peer, full_keys)

    def _on_snapshot_push(self, room: _Room, peer: _Peer, msg: dict) -> None:
        if peer.role == cp.ROLE_VIEWER:
            self._send(peer, cp.error_message(cp.E_READ_ONLY, "Viewers cannot push snapshots"))
            return
        if peer.role != cp.ROLE_HOST and room.doc.entries():
            self._send(peer, cp.error_message(cp.E_NOT_HOST,
                                              "Only the host can push a snapshot into a non-empty room"))
            return
        try:
            ops = [CrdtOp.from_wire(op) for op in cp.state_to_wire_ops(msg.get("state"))]
        except ProtocolError:
            self._send(peer, cp.error_message(cp.E_BAD_REQUEST, "snapshot_push.state must be an object"))
            return
        limit = self.now_ms() + cp.MAX_CLOCK_SKEW_MS
        future = [op.key for op in ops if op.hlc.ts_ms > limit]
        ops = [op for op in ops if op.hlc.ts_ms <= limit]
        forbidden = [op.key for op in ops if not cp.may_write_key(op.key, peer.peer_id, peer.role)]
        if forbidden:
            ops = [op for op in ops if cp.may_write_key(op.key, peer.peer_id, peer.role)]
        # A guest filling an empty room still respects other peers' locks.
        locked = {self._locked_uid(room, peer, op) for op in ops} - {0}
        if locked:
            ops = [op for op in ops if cp.lock_uid_for_key(op.key) not in locked]
        replace = msg.get("replace") is True and peer.role == cp.ROLE_HOST
        if replace:
            if len(ops) > cp.MAX_STATE_KEYS or sum(_op_bytes(op) for op in ops) > cp.MAX_STATE_BYTES:
                self._state_full(peer)
                return
            room.reset(ops)
            merged = ops
        else:
            merged, full_keys = [], []
            for op in ops:
                if not op.beats(room.doc.entry(op.key)):
                    continue
                if not room.fits(op):
                    full_keys.append(op.key)
                    continue
                room.apply(op)
                merged.append(op)
            if full_keys:
                self._state_full(peer, full_keys)
        if locked:
            self._send(peer, cp.error_message(cp.E_LOCKED, "Some ops target objects locked by another peer",
                                              uids=sorted(locked)))
        if forbidden:
            self._send(peer, cp.error_message(cp.E_BAD_REQUEST, "Some keys are not writable by this peer",
                                              keys=forbidden))
        if future:
            self._send(peer, cp.error_message(cp.E_BAD_REQUEST, "Ops must carry a current clock", keys=future))
        # Only what this piece changed goes out; a multi-piece push never
        # resends the whole room per piece.
        if merged or replace:
            self._send_state(room, cp.T_SNAPSHOT, {op.key: op.to_entry() for op in merged},
                             exclude=peer, replace=replace)

    def _on_presence(self, room: _Room, peer: _Peer, msg: dict) -> None:
        if not self._pose_ok(peer, msg.get("pose")):
            return
        peer.selected_uid = cp.parse_uid(msg.get("selected_uid"))
        peer.dragging_uid = cp.parse_uid(msg.get("dragging_uid"))
        peer.follow_peer_id = cp.parse_uid(msg.get("follow_peer_id"))
        peer.activity = cp.clamp_string(msg.get("activity"), cp.MAX_ACTIVITY_CHARS, peer.activity)
        renamed = False
        if isinstance(msg.get("name"), str):
            name = cp.clamp_string(msg.get("name"), cp.MAX_NAME_CHARS)
            if name and name != peer.name:
                peer.name, renamed = name, True
        renewed = False
        if peer.dragging_uid:
            # entries() expires first, so the lock may be gone by now.
            lock = next((l for l in room.locks.entries()
                         if l.uid == peer.dragging_uid and l.owner == peer.peer_id), None)
            if lock is not None:
                before = lock.expires_ms
                room.locks.renew(peer.dragging_uid, peer.peer_id)
                # Only re-announce when the lease moved meaningfully, to keep traffic low.
                renewed = lock.expires_ms - before >= self.lock_ttl_ms // 3
        peer.presence_pending = {
            "t": cp.T_PRESENCE, "from": peer.peer_id, "pose": msg.get("pose"),
            "selected_uid": peer.selected_uid, "dragging_uid": peer.dragging_uid,
            "follow_peer_id": peer.follow_peer_id, "activity": peer.activity,
        }
        for key in ("playhead_s", "duration_s"):
            seconds = cp.clamp_seconds(msg.get(key))
            if seconds is not None:
                peer.presence_pending[key] = seconds
        for key in ("playing", "loop", "clean_view"):
            if isinstance(msg.get(key), bool):
                peer.presence_pending[key] = msg[key]
        if peer.presence_timer is None:
            wait = peer.presence_sent + self.presence_interval - time.monotonic()
            if wait <= 0:
                self._flush_presence(room, peer)
            else:
                peer.presence_timer = asyncio.get_running_loop().call_later(wait, self._flush_presence, room, peer)
        if renamed:
            self._broadcast(room, room.peers_message())
        if renewed:
            self._broadcast(room, room.locks_message())

    def _flush_presence(self, room: _Room, peer: _Peer) -> None:
        peer.presence_timer = None
        message, peer.presence_pending = peer.presence_pending, None
        if message is None or peer.gone:
            return
        peer.presence_sent = time.monotonic()
        self._broadcast(room, message, exclude=peer)

    def _on_lock(self, room: _Room, peer: _Peer, msg: dict) -> None:
        uid = cp.parse_uid(msg.get("uid"))
        if not uid:
            self._send(peer, cp.error_message(cp.E_BAD_REQUEST, "lock.uid must be a positive integer"))
            return
        room.locks.expire()
        owner = room.locks.owner(uid)
        holder = room.find(owner or 0)
        holder = holder if holder is not peer else None
        action = msg.get("action")
        if action not in ("acquire", "release"):
            self._send(peer, cp.error_message(cp.E_BAD_REQUEST, "lock.action must be acquire or release"))
            return
        if peer.role == cp.ROLE_VIEWER:
            self._send(peer, cp.error_message(cp.E_READ_ONLY, f"Viewers cannot {action} locks"))
            return
        if holder is not None and peer.role != cp.ROLE_HOST:
            extra = {"uid": uid, "peer_id": holder.peer_id} if action == "acquire" else {}
            self._send(peer, cp.error_message(cp.E_LOCKED, f"Locked by {holder.name}", **extra))
            return
        if action == "acquire":
            mine = owner == peer.peer_id
            if not mine and len(room.locks.held_by(peer.peer_id)) >= cp.MAX_LOCKS_PER_PEER:
                self._send(peer, cp.error_message(
                    cp.E_STATE_FULL, f"A peer can hold at most {cp.MAX_LOCKS_PER_PEER} locks", uid=uid))
                return
            before = next((l.expires_ms for l in room.locks.entries() if l.uid == uid), 0) if mine else 0
            room.locks.acquire(uid, peer.peer_id, host_override=True)  # host override, or free / ours
            after = next(l.expires_ms for l in room.locks.entries() if l.uid == uid)
            # A renewal is only announced when the lease moved meaningfully.
            if not mine or after - before >= self.lock_ttl_ms // 3:
                self._broadcast(room, room.locks_message())
        elif room.locks.release(uid, peer.peer_id, host_override=True):
            self._broadcast(room, room.locks_message())

    def _on_role(self, room: _Room, peer: _Peer, msg: dict) -> None:
        target = room.find(cp.parse_uid(msg.get("target_peer_id")))
        if target is None:
            self._send(peer, cp.error_message(cp.E_NO_PEER, "No such peer"))
            return
        if target.role == cp.ROLE_HOST:
            self._send(peer, cp.error_message(cp.E_BAD_ROLE, "The host cannot be demoted"))
            return
        if msg.get("role") not in cp.ASSIGNABLE_ROLES:
            self._send(peer, cp.error_message(cp.E_BAD_ROLE, "Role must be editor or viewer"))
            return
        target.role = msg["role"]
        released = target.role == cp.ROLE_VIEWER and bool(room.locks.release_all_for_peer(target.peer_id))
        self._broadcast(room, room.peers_message())
        if released:
            self._broadcast(room, room.locks_message())

    def _on_workshop(self, room: _Room, peer: _Peer, msg: dict) -> None:
        if msg.get("default_role") not in cp.ASSIGNABLE_ROLES:
            self._send(peer, cp.error_message(cp.E_BAD_ROLE, "default_role must be editor or viewer"))
            return
        room.default_role = msg["default_role"]
        released = False
        if msg.get("apply_to_existing") is True:
            for other in room.peers():
                if other is peer or other.role == cp.ROLE_HOST:
                    continue
                other.role = room.default_role
                if room.default_role == cp.ROLE_VIEWER and room.locks.release_all_for_peer(other.peer_id):
                    released = True
        self._broadcast(room, room.peers_message())
        if released:
            self._broadcast(room, room.locks_message())

    def _on_kick(self, room: _Room, peer: _Peer, msg: dict) -> None:
        target = room.find(cp.parse_uid(msg.get("target_peer_id")))
        if target is None:
            self._send(peer, cp.error_message(cp.E_NO_PEER, "No such peer"))
            return
        if target is peer:
            self._send(peer, cp.error_message(cp.E_BAD_REQUEST, "The host cannot kick themselves"))
            return
        self._send(target, {"t": cp.T_KICKED, "reason": cp.clamp_string(msg.get("reason"), cp.MAX_REASON_CHARS)})
        self._force_close(room, target, cp.CLOSE_KICKED, "kicked")

    def _on_summon(self, room: _Room, peer: _Peer, msg: dict) -> None:
        if not self._pose_ok(peer, msg.get("pose")):
            return
        self._broadcast(room, {"t": cp.T_SUMMON, "from": peer.peer_id, "name": peer.name,
                               "pose": msg.get("pose")}, exclude=peer)


_HANDLED = frozenset({cp.T_OP, cp.T_SNAPSHOT_PUSH, cp.T_PRESENCE, cp.T_LOCK, cp.T_ROLE, cp.T_WORKSHOP,
                      cp.T_KICK, cp.T_SUMMON})


__all__ = ["WebSocket", "WebSocketError", "HandshakeError", "ConnectionClosed", "CollabError",
           "CollabWsClient", "CollabLanServer", "connect_websocket", "encode_frame", "read_frame",
           "accept_key", "room_url", "OP_TEXT", "OP_BINARY", "OP_CONT", "OP_PING", "OP_PONG", "OP_CLOSE"]
