"""Build the self-contained, event-only replay reader (requires .NET 10 SDK)."""
from pathlib import Path
import hashlib
import json
import shutil
import subprocess


def _find_dotnet10() -> str:
    candidates = []
    found = shutil.which('dotnet')
    if found:
        candidates.append(found)
    user_dotnet = Path.home() / '.dotnet' / 'dotnet.exe'
    if user_dotnet.is_file() and str(user_dotnet) not in candidates:
        candidates.append(str(user_dotnet))
    for exe in candidates:
        probe = subprocess.run([exe, '--list-sdks'], capture_output=True, text=True)
        if probe.returncode == 0 and any(line.strip().startswith('10.') for line in probe.stdout.splitlines()):
            return exe
    raise RuntimeError('DollyReplayIndex.exe requires the .NET 10 SDK (dotnet 10.0.x)')


def record_hash(root: Path) -> str:
    reader = root / 'native/bin/win64/DollyReplayIndex.exe'
    digest = hashlib.sha256(reader.read_bytes()).hexdigest()
    metadata = root / 'native/build_info.json'
    if metadata.is_file():
        info = json.loads(metadata.read_text(encoding='utf-8'))
        if isinstance(info, dict) and info.get('replay_index_sha256') != digest:
            info['replay_index_sha256'] = digest
            metadata.write_text(json.dumps(info, indent=2) + '\n', encoding='utf-8')
    return digest


def main():
    root = Path(__file__).resolve().parents[1]
    out_dir = root / 'native/bin/win64'
    out_dir.mkdir(parents=True, exist_ok=True)
    work_dir = root / 'build/replay_index'
    dotnet = _find_dotnet10()
    base_cmd = [
        dotnet, 'publish', str(root / 'native/replay_index/DollyReplayIndex.csproj'),
        '-c', 'Release', '-o', str(out_dir), '--nologo', '-v', 'quiet',
        f'-p:BaseIntermediateOutputPath={work_dir / "obj"}\\',
        f'-p:BaseOutputPath={work_dir / "bin"}\\',
    ]
    res = subprocess.run(base_cmd + ['-p:RestoreLockedMode=true'], cwd=root, capture_output=True, text=True)
    if res.returncode != 0:
        combined = (res.stdout or '') + (res.stderr or '')
        if 'NU1004' in combined and 'Microsoft.NET.ILLink.Tasks' in combined:
            scratch_lock = work_dir / 'packages.lock.json'
            subprocess.run(base_cmd + ['-p:RestoreLockedMode=false', f'-p:NuGetLockFilePath={scratch_lock}'],
                           cwd=root, check=True)
        else:
            if res.stdout:
                print(res.stdout, end='')
            if res.stderr:
                print(res.stderr, end='', file=__import__('sys').stderr)
            raise subprocess.CalledProcessError(res.returncode, res.args)
    record_hash(root)


if __name__ == '__main__':
    main()
