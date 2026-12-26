# Contributing

## Contributors and credits

Thanks to [EsteemFPS](https://www.youtube.com/@EsteemFPS) for creating a
[Dolly tutorial](https://www.youtube.com/watch?v=6l0pWXf1sVo) and helping
more players get started with the editor.

[@paralin](https://github.com/paralin) contributed
Linux/Proton Steam discovery, Wine mount-point handling and interrupted
plugin-cleanup recovery. The full [credits](CREDITS.md) record Dolly's creator,
contributors, project references and supporting tools.

When contributing, include your preferred credit name or handle and a short
description of the work. Identify any upstream code, license and provenance
that should be retained alongside it.

## Development

Keep documentation concise and focused on setup, controls and troubleshooting.
Detailed build procedures and test results belong in the guides under docs/.

This branch builds the host application and CLI in Blood from the workspace at
the repository root (`workspace.blood`). Native in-game features require the
matching C++ DX11 helper under `native/`, assets and build metadata from the
checkout. See [DESIGN.md](DESIGN.md) and [BUILDING.md](docs/BUILDING.md).

### Installing Blood (and the `s4wave/blood` fork)

Install the Blood toolchain (`blood`) and a C compiler (`clang`). If a feature
or test requires changes from the public [s4wave/blood](https://github.com/s4wave/blood)
fork before they land in an upstream release, build the fork from source using
the upstream seed release pinned in `.github/release/seed.json`:

```console
git clone https://github.com/s4wave/blood.git
cd blood
blood build blood.drive.main -o blood-fork
blood-fork build --std-store ./std-store
```

Prebuilt `s4wave/blood` CI artifacts (`blood-linux-x86_64`, `blood-linux-arm64`,
`blood-macos-arm64`) are also available from the `fork.yml` workflow runs on
[github.com/s4wave/blood/actions](https://github.com/s4wave/blood/actions).

### Checking, testing and building

Run workspace checks, linting, tests and the CLI build from the repository root:

```console
blood check
blood lint
blood test
blood build cmd/dolly
```

These tests do not qualify Windows, the game, or rendered output. For camera or
transport changes, describe the tested replay state and distinguish simulated
checks from observations in the native game. Do not commit personal replays,
diagnostic exports, recovery journals, credentials or build outputs.

Keep the launcher restricted to its own development/insecure process and
retain journaled gameinfo recovery. The bundled official unlocker has pinned
provenance; do not replace it silently.

For bug reports, include the Dolly version, the action that failed and the
relevant error text. Review diagnostics before posting them publicly: a local
diagnostic export can contain installation paths and replay names.

## C++ formatting

Owned files under native/include, native/src and native/tests use clang-format
18.1.8. The formatter is a contributor tool; it is not needed to run Dolly or
build the Windows EXE. Vendor sources keep their upstream formatting.

```console
python -m pip install clang-format==18.1.8
python tools/format_cpp.py --check
python tools/format_cpp.py --write
```

The helper checks protected tokens, literals, preprocessing boundaries and a
second formatting pass before writing. Keep formatting changes separate from
behavior changes so both are reviewable.
