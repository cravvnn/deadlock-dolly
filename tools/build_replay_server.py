"""Build the live replay engine (requires Go 1.25+): DollyReplayServer.exe from
native/replay_server, with no cgo and the module graph pinned in go.mod.

The package ships the server only when native/build_info.json names its hash
(tools/build_native.py records it on the next native build); a rebuild here refreshes
that hash so a newer server is never left out of, or mismatched in, the package.
"""
from pathlib import Path
import hashlib
import json
import os
import subprocess


def record_hash(root: Path) -> str:
    server = root / "native/bin/win64/DollyReplayServer.exe"
    digest = hashlib.sha256(server.read_bytes()).hexdigest()
    metadata = root / "native/build_info.json"
    if metadata.is_file():
        info = json.loads(metadata.read_text(encoding="utf-8"))
        if isinstance(info, dict) and info.get("replay_server_sha256") != digest:
            info["replay_server_sha256"] = digest
            metadata.write_text(json.dumps(info, indent=2) + "\n", encoding="utf-8")
    return digest


def main():
    root = Path(__file__).resolve().parents[1]
    out_dir = root / "native/bin/win64"
    out_dir.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, CGO_ENABLED="0", GOFLAGS="-mod=readonly")
    subprocess.run(["go", "build", "-trimpath", "-ldflags", "-s -w", "-o",
                    str(out_dir / "DollyReplayServer.exe"), "./cmd/DollyReplayServer"],
                   cwd=root / "native/replay_server", env=env, check=True)
    record_hash(root)


if __name__ == "__main__":
    main()
