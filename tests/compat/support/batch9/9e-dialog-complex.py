from pathlib import Path
import subprocess as s, os, json, re, statistics, shutil, hashlib

E = Path('/home/wwt/Documents/Codex/2026-12-04/batch-8/work/batch9-evidence')
O = E / '9e-dialog-complex-reviewed-20261205-203647'
O.mkdir(exist_ok=False)
assert s.run(['pgrep', '-f', '^mime-vmm$'], capture_output=True).returncode == 1
(O / 'build-id.txt').write_text(s.check_output(
    ['readelf', '-n', str(E/'9e-review-final-2-bin/mime')], text=True).split('Build ID: ')[1].split()[0] + '\n')
(O / 'binaries.json').write_text(json.dumps({
    k: hashlib.sha256((E / v / 'mime').read_bytes()).hexdigest()
    for k, v in [('A', 'go-gm-bin'), ('B', '9e-review-final-2-bin')]
}, indent=2))

for i, arm in enumerate('BAAB'):
    variant = f'9e-dialog-complex-reviewed-20261205-203647-{i}-candidate'
    box = E / variant
    box.mkdir(exist_ok=False)
    for n in ['data', 'cache']:
        s.run(['cp', '-a', '--reflink=always', str(E / 'compat-baseline' / n), str(box / n)], check=True)
    env = {**os.environ, 'MIME_BATCH6_BINARY': str(E / ('go-gm-bin' if arm == 'A' else '9e-review-final-2-bin') / 'mime')}
    cmd = ['dbus-run-session', '--', 'bash', str(E / 'private-wayland.sh'), str(box),
           'python3', str(Path(__file__).with_name('9e-compat-ab.py')), variant, str(E / 'probes'), 'batch9d-dialog-complex-*.exe']
    s.run(cmd, env=env, check=True)
    print('completed', i, arm, flush=True)

rows = []
for arch in ['x64', 'x86']:
    vals = {}
    for i, arm in enumerate('BAAB'):
        log = (E / f'9e-dialog-complex-reviewed-20261205-203647-{i}-candidate' / f'batch9d-dialog-complex-{arch}.log').read_text()
        assert 'REGRESSION PASS' in log
        for key, value in re.findall(r'METRIC (\S+) (\d+) us', log):
            vals.setdefault(key, {}).setdefault(arm, []).append(int(value))
    for key, arms in vals.items():
        a, b = statistics.median(arms['A']), statistics.median(arms['B'])
        rows.append(dict(arch=arch, metric=key, A=arms['A'], B=arms['B'],
                         A_median=a, B_median=b, change_pct=round(100 * (b / a - 1), 2)))

(O / 'summary.json').write_text(json.dumps(rows, indent=2))
print(json.dumps([{k: v for k, v in r.items() if k not in ['A', 'B']} for r in rows], indent=2))
