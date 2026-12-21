"""Build the replay track reader (requires Go 1.25+): hero positions read from a .dem with
s2replay, pinned in native/replay_tracks/go.mod."""
from pathlib import Path
import hashlib
import json
import os
import subprocess


def record_hash(root: Path) -> str:
    tracks = root / "native/bin/win64/DollyReplayTracks.exe"
    digest = hashlib.sha256(tracks.read_bytes()).hexdigest()
    metadata = root / "native/build_info.json"
    if metadata.is_file():
        info = json.loads(metadata.read_text(encoding="utf-8"))
        if isinstance(info, dict) and info.get("replay_tracks_sha256") != digest:
            info["replay_tracks_sha256"] = digest
            metadata.write_text(json.dumps(info, indent=2) + "\n", encoding="utf-8")
    return digest


def main():
    root = Path(__file__).resolve().parents[1]
    out_dir = root / "native/bin/win64"
    out_dir.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, CGO_ENABLED="0", GOFLAGS="-mod=readonly")
    subprocess.run(["go", "build", "-trimpath", "-ldflags", "-s -w", "-o",
                    str(out_dir / "DollyReplayTracks.exe"), "."],
                   cwd=root / "native/replay_tracks", env=env, check=True)
    record_hash(root)


if __name__ == "__main__":
    main()
