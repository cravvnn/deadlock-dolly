"""Build the live replay engine (requires Go 1.25+): DollyReplayServer.exe from
native/replay_server, with no cgo and the module graph pinned in go.mod."""
from pathlib import Path
import os
import subprocess


def main():
    root = Path(__file__).resolve().parents[1]
    env = dict(os.environ, CGO_ENABLED="0", GOFLAGS="-mod=readonly")
    subprocess.run(["go", "build", "-trimpath", "-ldflags", "-s -w", "-o",
                    str(root / "native/bin/win64/DollyReplayServer.exe"), "./cmd/DollyReplayServer"],
                   cwd=root / "native/replay_server", env=env, check=True)


if __name__ == "__main__":
    main()
