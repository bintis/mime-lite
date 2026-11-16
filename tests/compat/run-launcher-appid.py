#!/usr/bin/env python3
"""Host-only launcher app_id fallback regression; never starts a VM.

  python3 -I tests/compat/run-launcher-appid.py
"""
import os
from pathlib import Path
import subprocess
import tempfile


def main():
    root = Path(__file__).resolve().parents[2]
    with tempfile.TemporaryDirectory(prefix='mime-launcher-appid-') as directory:
        binary = Path(directory) / 'test-launcher-appid'
        subprocess.run([
            'clang', '-std=c23', '-D_GNU_SOURCE', '-g', '-O1',
            '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
            '-I' + str(root / 'host'), '-I' + str(root / 'include'),
            str(root / 'tests/compat/launcher-appid-host.c'),
            str(root / 'host/linux/launcher.c'),
            str(root / 'host/util.c'),
            '-lpthread', '-o', str(binary),
        ], check=True)
        env = {**os.environ, 'ASAN_OPTIONS': 'detect_leaks=1:halt_on_error=1',
               'UBSAN_OPTIONS': 'halt_on_error=1'}
        subprocess.run([str(binary)], env=env, check=True, timeout=10)


if __name__ == '__main__':
    main()
