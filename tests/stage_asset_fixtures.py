"""Synthetic stock assets for the Stage FX / Stage SFX readers: compiled
resources whose blocks hold JSON (decoded by ``json_decoder`` in place of the
native KV3 reader), an in-memory archive and a stock-shaped VPK writer."""
import binascii
import json
import struct
from pathlib import Path, PurePosixPath

from dolly import source2_assets


def resource(blocks=(), trailing=b"") -> bytes:
    """A header-12 compiled resource with ``blocks`` ``[(tag, bytes), ...]``
    and ``trailing`` bytes after the last block (a sound's audio stream)."""
    count = len(blocks)
    table = 16
    data_at = table + 12 * count
    header = struct.pack("<IHHII", 0, 12, 0, 8, count)
    entries, body = bytearray(), bytearray()
    for index, (tag, content) in enumerate(blocks):
        at = table + 12 * index
        offset = data_at + len(body)
        entries += struct.pack("<4sII", tag.encode("ascii"), offset - (at + 4), len(content))
        body += content
    data = header + bytes(entries) + bytes(body) + trailing
    return struct.pack("<I", len(data)) + data[4:]


def kv3(tag="DATA", root=None, **extra):
    """A resource whose ``tag`` block holds ``root`` as JSON (plus ``extra``
    blocks by tag)."""
    blocks = [(tag, json.dumps(root).encode("utf-8"))] if root is not None else []
    blocks += [(name, json.dumps(value).encode("utf-8")) for name, value in extra.items()]
    return resource(blocks)


def json_decoder(payload, block, index):
    """Stands in for ``source2_assets.native_kv3``: the ``index``-th ``block``
    of ``payload`` parsed as JSON."""
    found = [(offset, size) for tag, offset, size in source2_assets.resource_blocks(payload)
             if tag == block]
    if index >= len(found):
        return None
    offset, size = found[index]
    return json.loads(bytes(payload)[offset:offset + size].decode("utf-8"))


class MemoryArchive:
    """``StockArchive``'s read / exists / names over a dictionary."""

    def __init__(self, files=None):
        self.files = {k.casefold(): v for k, v in (files or {}).items()}
        self.reads = []

    def exists(self, path):
        return isinstance(path, str) and path.casefold() in self.files

    def names(self, prefix="", suffix=""):
        return sorted(name for name in self.files
                      if name.startswith(prefix.casefold()) and name.endswith(suffix.casefold()))

    def read(self, path, max_bytes=None):
        self.reads.append(path)
        try:
            return self.files[path.casefold()]
        except KeyError:
            raise ValueError("Named VPK resource missing: " + path) from None


def write_vpk(path: Path, files: dict) -> Path:
    """A v1 ``pak01_dir.vpk`` holding ``files`` (path -> bytes) in its own
    data section (archive index 0x7FFF)."""
    path.parent.mkdir(parents=True, exist_ok=True)
    groups = {}
    for name, content in files.items():
        pure = PurePosixPath(name)
        extension = pure.suffix[1:]
        stem = pure.name[:-(len(extension) + 1)]
        groups.setdefault(extension, {}).setdefault(str(pure.parent), []).append((stem, content))
    tree, payload = bytearray(), bytearray()
    for extension in sorted(groups):
        tree += extension.encode() + b"\0"
        for directory in sorted(groups[extension]):
            tree += (directory or " ").encode() + b"\0"
            for stem, content in sorted(groups[extension][directory]):
                tree += stem.encode() + b"\0"
                crc = binascii.crc32(content) & 0xFFFFFFFF
                tree += struct.pack("<IHHIIH", crc, 0, 0x7FFF, len(payload), len(content), 0xFFFF)
                payload += content
            tree += b"\0"
        tree += b"\0"
    tree += b"\0"
    path.write_bytes(struct.pack("<III", 0x55AA1234, 1, len(tree)) + tree + payload)
    return path
