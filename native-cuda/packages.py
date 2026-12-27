"""Download the UCRT64 build dependencies into the private build tree."""
from concurrent.futures import ThreadPoolExecutor
import hashlib
from pathlib import Path
import subprocess

base = 'https://repo.msys2.org/mingw/ucrt64/'
lock = Path(__file__).with_name('ucrt64.sha256')


def download(entry):
    digest, name = entry.split()
    file = Path(name)
    if not file.is_file() or hashlib.sha256(file.read_bytes()).hexdigest() != digest:
        subprocess.run(['curl.exe', '-fsSL', '--retry', '2', base + name, '-o', name], check=True)
    if hashlib.sha256(file.read_bytes()).hexdigest() != digest:
        raise RuntimeError(f'Unexpected SHA-256 for {name}')
    return file


if __name__ == '__main__':
    with ThreadPoolExecutor(6) as pool:
        packages = list(pool.map(download, lock.read_text().splitlines()))
    for file in packages:
        subprocess.run(['tar.exe', '-xf', file, '--exclude=.MTREE', '--exclude=.PKGINFO',
                        '--exclude=.BUILDINFO'], check=True)
    Path('ucrt64/installed.sha256').write_bytes(lock.read_bytes())

