"""File-dialog cold-close gate: per-boot statistics + negative control.

Usage: 9e-perf-gate-ab.py <control|real> <blocks> [seed]

control: A and B are both the GM binary  -> measures the noise floor.
real   : A = GM (go-gm-bin), B = GO (go-event-bin).

Each block is 4 boots in BAAB or ABBA order (2 boots per binary, random orientation),
so host drift cancels out. Every boot runs the existing
batch9d-dialog-paint-perf-x64/x86 probes once; the first five closes of that
process are the cold-close samples.
"""
import hashlib
import json
import os
import random
import re
import statistics
import subprocess as s
import sys
import time
from pathlib import Path

E = Path('/home/wwt/Documents/Codex/2026-12-04/batch-8/work/batch9-evidence')
mode = sys.argv[1]
blocks = int(sys.argv[2])
seed = int(sys.argv[3]) if len(sys.argv) > 3 else 20261205
assert mode in ("control", "real")

stamp = time.strftime("%Y%m%d-%H%M%S")
O = E / f"9e-perf-gate-{mode}-{stamp}"
O.mkdir()
assert s.run(["pgrep", "-f", "^mime-vmm$"], capture_output=True).returncode == 1

ABIN = E / os.environ.get("MIME_GATE_A","go-gm-bin") / "mime"
BBIN = E / "go-event-bin" / "mime" if mode == "real" else ABIN
if os.environ.get("MIME_GATE_B"):
    BBIN = (E / os.environ["MIME_GATE_B"] / "mime").resolve()
(O / "binaries.json").write_text(json.dumps({
    "mode": mode,
    "A": {"path": str(ABIN.relative_to(E)), "sha256": hashlib.sha256(ABIN.read_bytes()).hexdigest()},
    "B": {"path": str(BBIN.relative_to(E)), "sha256": hashlib.sha256(BBIN.read_bytes()).hexdigest()},
}, indent=2))

rng = random.Random(seed)
order = []
for b in range(blocks):
    block = "BAAB" if random.Random(f"{seed}-{b}").random() < 0.5 else "ABBA"
    order.extend(block)
(O / "order.txt").write_text("".join(order) + "\n")

boots = []
for i, arm in enumerate(order):
    variant = f"9e-perf-gate-{mode}-{stamp}-{i}-candidate"
    box = E / variant
    box.mkdir(exist_ok=False)
    for n in ("data", "cache"):
        s.run(["cp", "-a", "--reflink=always", str(E / "compat-baseline" / n), str(box / n)], check=True)
    env = {**os.environ, "MIME_BATCH6_BINARY": str(ABIN if arm == "A" else BBIN)}
    cmd = ["dbus-run-session", "--", "bash", str(E / "private-wayland.sh"), str(box),
           "python3", str(Path(__file__).with_name('9e-compat-ab.py')), variant, str(E / "probes"),
           "batch9d-dialog-paint-perf-*.exe"]
    started = time.monotonic()
    s.run(cmd, env=env, check=True)
    boot = {"index": i, "arm": arm, "variant": variant,
            "wall_s": round(time.monotonic() - started, 2)}
    boot_ms = box / "boot-ms.txt"
    if boot_ms.is_file():
        boot["boot_ms"] = int(boot_ms.read_text().strip())
    for arch in ("x64", "x86"):
        text = (box / f"batch9d-dialog-paint-perf-{arch}.log").read_text(errors="replace")
        boot[f"{arch}_pass"] = "REGRESSION PASS" in text
        if boot[f"{arch}_pass"]:
            values = [(k, int(v)) for k, v in re.findall(r"METRIC (\S+) (\d+) us", text)]
            boot[arch] = values
    boots.append(boot)
    (O / "boots.json").write_text(json.dumps(boots, indent=1))
    print("completed", i, arm, f"{boot['wall_s']}s", flush=True)

METRICS = ["dialog-close-first", "dialog-painted-first", "dialog-visible-first", "dialog-redraw-first",
           "dialog-close-steady", "dialog-painted-steady", "dialog-visible-steady", "dialog-redraw-steady"]


def per_boot(arch, name, want):
    out = []
    for boot in boots:
        if boot["arm"] != want or not boot.get(f"{arch}_pass"):
            continue
        vals = [v for k, v in boot[arch] if k == name]
        if name.endswith("-first"):
            vals = vals[:5]
        out.append(statistics.median(vals) if vals else None)
    return [v for v in out if v is not None]


def boot_pct(pa, pb, fn):
    if not pa or not pb:
        return None
    a, b = fn(pa), fn(pb)
    return None if a == 0 else round(100 * (b / a - 1), 2)


def bootstrap(pa, pb, fn, n=20000):
    rng2 = random.Random(seed)
    base = boot_pct(pa, pb, fn)
    if base is None:
        return None
    vals = []
    for _ in range(n):
        sa = [rng2.choice(pa) for _ in pa]
        sb = [rng2.choice(pb) for _ in pb]
        pct = boot_pct(sa, sb, fn)
        if pct is not None:
            vals.append(pct)
    vals.sort()
    return [round(vals[int(0.025 * len(vals))], 2), round(vals[int(0.975 * len(vals)) - 1], 2)]


rows = []
for arch in ("x64", "x86"):
    for name in METRICS:
        pa, pb = per_boot(arch, name, "A"), per_boot(arch, name, "B")
        pooled_a, pooled_b = [], []
        for boot in boots:
            if not boot.get(f"{arch}_pass"):
                continue
            vals = [v for k, v in boot[arch] if k == name]
            if name.endswith("-first"):
                vals = vals[:5]
            (pooled_a if boot["arm"] == "A" else pooled_b).extend(vals)
        rows.append({
            "arch": arch, "metric": name,
            "A_boots": len(pa), "B_boots": len(pb),
            "A_boot_median": round(statistics.median(pa), 1) if pa else None,
            "B_boot_median": round(statistics.median(pb), 1) if pb else None,
            "pct_boot_median": boot_pct(pa, pb, statistics.median),
            "pct_boot_mean": boot_pct(pa, pb, statistics.mean),
            "ci95_boot_median": bootstrap(pa, pb, statistics.median),
            "pct_pooled_median": boot_pct(pooled_a, pooled_b, statistics.median),
            "A_boot_values": [round(v, 1) for v in pa],
            "B_boot_values": [round(v, 1) for v in pb],
        })

order_meta = {
    "mode": mode, "order": "".join(order), "blocks": blocks, "seed": seed,
    "started": stamp, "loadavg": os.getloadavg(),
    "boot_ms_A": [b.get("boot_ms") for b in boots if b["arm"] == "A"],
    "boot_ms_B": [b.get("boot_ms") for b in boots if b["arm"] == "B"],
}
(O / "summary.json").write_text(json.dumps({"meta": order_meta, "rows": rows}, indent=1))

lines = [f"mode={mode} order={''.join(order)}"]
for r in rows:
    lines.append(
        f"{r['arch']:>3} {r['metric']:<24} boots {r['A_boots']}/{r['B_boots']} "
        f"A={r['A_boot_median']} B={r['B_boot_median']} "
        f"bootmed={r['pct_boot_median']:+.2f}% ci95={r['ci95_boot_median']} "
        f"bootmean={r['pct_boot_mean']:+.2f}% pooledmed={r['pct_pooled_median']:+.2f}%")
(O / "summary.txt").write_text("\n".join(lines) + "\n")
print("\n".join(lines))
