import collections
import os,json,hashlib
import csv
from pathlib import Path
import shutil
import subprocess
import sys
import time

root = Path('/home/wwt/Documents/Codex/2026-12-04/batch-8/work/batch9-evidence')
wrapper = root / 'isolated-mime.sh'
variant, bindir, *patterns = sys.argv[1:]
box = root / variant
bindir = Path(bindir).resolve()
files = sorted(bindir.glob('*.exe')) if not patterns else sorted({p for glob in patterns for p in bindir.glob(glob)})
files = [p for p in files if p.suffix.lower() == ".exe"]
if not files:
    raise SystemExit('No regression binaries')

def invoke(log, *args, timeout=55):
    with (box / log).open('wb') as output:
        return subprocess.run(['bash', wrapper, variant, *args], stdout=output, stderr=subprocess.STDOUT,
                              timeout=timeout).returncode

def running():
    stamp = box / 'runtime.path'
    return stamp.is_file() and (Path(stamp.read_text().strip()) / 'mime/mime.sock').is_socket()

binary=Path(os.environ['MIME_BATCH6_BINARY']).resolve()
assert binary.parent.parent==root and binary.parent.name.endswith('-bin')
sha=lambda p:hashlib.sha256(p.read_bytes()).hexdigest()
assert subprocess.run(['pgrep','-f','^mime-vmm$'],capture_output=True).returncode==1
(box/'test-fixtures.json').write_text(json.dumps({str(p):sha(p) for p in files},indent=2))
counts = collections.Counter()
try:
    start = time.monotonic_ns()
    if invoke('boot.log', 'up'):
        raise SystemExit(f'{variant}: boot failed')
    (box / 'boot-ms.txt').write_text(f'{(time.monotonic_ns() - start) // 1_000_000}\n')
    pids=subprocess.check_output(['pgrep','-f','^mime-vmm$'],text=True).split();assert len(pids)==1
    actual=Path('/proc/'+pids[0]+'/exe');assert actual.samefile(binary) and sha(actual)==sha(binary)
    (box/'binary-identity.json').write_text(json.dumps({'selected':str(binary),'selected_sha256':sha(binary),'pid':pids[0],'exe':os.readlink(actual),'actual_sha256':sha(actual)},indent=2))
    with (box / 'results.tsv').open('w') as result:
        writer = csv.writer(result, delimiter='\t')
        writer.writerow(['name','status','rc','duration_ms','binary_sha256','test_sha256'])
        for exe in files:
            start = time.monotonic_ns()
            name = exe.stem
            try:
                rc = invoke(name + '.log', 'run', *(['--admin'] if name.startswith(('batch8e-io-', 'msi-component-catalog-', 'batch9c-registry-backup-', 'batch9c-dpapi-system-', 'batch9f-tdh-', 'batch9f-etw-', 'batch9-wave2-', 'batch9b-vbscript-')) else []), str(exe))
                text = (box / (name + '.log')).read_text(errors='replace').splitlines()
                status = 'PASS' if rc == 0 and any('REGRESSION PASS' in line or line.strip().endswith(': PASS') or line.strip() == 'MSVCRT POSITIONAL PRINTF PASS' or 'window-maximize-workarea summary: failures=0' in line for line in text) and not any(
                    line.startswith('FAIL ') for line in text) else 'FAIL'
            except subprocess.TimeoutExpired:
                rc, status = 124, 'TIMEOUT'
            counts[status] += 1
            writer.writerow([name, status, rc, (time.monotonic_ns() - start) // 1_000_000,sha(binary),sha(exe)])
            result.flush()
            if not running():
                raise SystemExit(f'{variant}: VM stopped during {name}')
finally:
    if running():
        assert invoke('down.log','down')==0
    state = box / 'state/mime/vmm.log'
    if state.is_file():
        shutil.copyfile(state, box / 'vmm.log')
print(variant, dict(counts), flush=True)
