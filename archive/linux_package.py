"""Build a portable source bundle with pinned official GNU/Linux SDKs, no local data."""
import hashlib
from pathlib import Path
import tarfile
from urllib.request import urlopen

from archive.sync import LINUX_LIBS

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / 'build'
HASHES = {'x86_64': 'afad1dddd4c490dba0c5e9e027d9139491f6aa8fde4a2c22b2d6276c0e5cdc04',
          'aarch64': 'ae19f8838c5aad5c9c97a1f41f4e6033f4b07b49c6c14c83cc0429a2ecb44602'}


def build(machine):
    name, digest = LINUX_LIBS[machine]
    cache = BUILD / 'sdkcheck' / name
    cache.parent.mkdir(exist_ok=True, parents=True)
    if not cache.exists():
        with urlopen('https://wwcdn.weixin.qq.com/node/wwcomm/' + name, timeout=60) as r:
            data = r.read()
    else:
        data = cache.read_bytes()
    if hashlib.sha256(data).hexdigest() != HASHES[machine]:
        raise ValueError('SDK archive checksum mismatch')
    if not cache.exists():
        cache.write_bytes(data)
    with tarfile.open(cache) as sdk:
        lib = sdk.extractfile('C_sdk/libWeWorkFinanceSdk_C.so').read()
    if hashlib.sha256(lib).hexdigest() != digest:
        raise ValueError('SDK checksum mismatch')
    dest = BUILD / machine / 'libWeWorkFinanceSdk_C.so'
    dest.parent.mkdir(exist_ok=True, parents=True)
    dest.write_bytes(lib)
    with tarfile.open(BUILD / f'WeCom-Linux-{machine}.tar.gz', 'w:gz') as bundle:
        for mod in ('__init__', 'finance', 'settings', 'sync', 'store', 'vault', 'server', 'events'):
            bundle.add(ROOT / 'archive' / f'{mod}.py', f'archive/{mod}.py')
        bundle.add(dest, 'archive/' + dest.name)
        for file in ('docs/server.md', 'deploy/wecom-archive.service', 'deploy/requirements.txt', 'LICENSE'):
            bundle.add(ROOT / file, file)
        for test in sorted((ROOT / 'tests').glob('test_*.py')):
            bundle.add(test, 'tests/' + test.name)


if __name__ == '__main__':
    for arch in LINUX_LIBS:
        build(arch)
