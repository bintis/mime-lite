#!/usr/bin/env python3
"""Isolated private-mount DHCP lease lifecycle + link counter verifier for 826c894f."""
import datetime, hashlib, json, os, socket, struct, subprocess, sys, tempfile
from pathlib import Path

R = Path("/home/wwt/Documents/Codex/2026-12-04/batch-8")
S = R / "work/mime-upstream-batch9"
E = R / "work/batch9-evidence"
BINARY = Path(sys.argv[1]).resolve()
TESTDIR = Path(sys.argv[2]).resolve()

def sha(p): return hashlib.sha256(Path(p).read_bytes()).hexdigest()

def pick_iface():
    for p in sorted(Path("/sys/class/net").iterdir()):
        name = p.name
        if name == "lo": continue
        try:
            idx = int((p / "ifindex").read_text().strip())
            state = (p / "operstate").read_text().strip()
            rx = int((p / "statistics/rx_bytes").read_text().strip())
            if state == "up" or rx > 0:
                return name, idx
        except Exception:
            pass
    for p in sorted(Path("/sys/class/net").iterdir()):
        if p.name != "lo":
            return p.name, int((p / "ifindex").read_text().strip())
    raise RuntimeError("No non-loopback interface")

def make_bootp_lease(ip_str, lease_secs):
    pkt = bytearray(300)
    pkt[0] = 2 # BOOTREPLY
    pkt[236:240] = b"\x63\x82\x53\x63"
    at = 240
    pkt[at:at+6] = bytes([54, 4]) + socket.inet_aton(ip_str); at += 6
    pkt[at:at+6] = bytes([51, 4]) + struct.pack(">I", lease_secs); at += 6
    pkt[at] = 255
    return bytes(pkt)

def main():
    iface, idx = pick_iface()
    if "--inside" not in sys.argv:
        stamp = datetime.datetime.now(datetime.timezone(datetime.timedelta(hours=8))).strftime("%Y%m%d-%H%M%S")
        box = E / f"9e-dhcp-lifecycle-{stamp}-candidate"
        box.mkdir()
        for p in ("data", "cache"):
            subprocess.run(["cp", "-a", "--reflink=always", str(E / "compat-baseline" / p), str(box / p)], check=True)
        for d in ("state", "config", "mount/nm", "mount/netd", "mount/dhcpcd"):
            (box / d).mkdir(parents=True, exist_ok=True)
        print("BOX", box, flush=True)
        subprocess.run(["dbus-run-session", "--", "bash", str(E / "private-wayland.sh"), str(box),
                        "python3", str(Path(__file__).resolve()), str(BINARY), str(TESTDIR), "--inside", str(box)],
                       check=True)
        return

    box = Path(sys.argv[sys.argv.index("--inside") + 1])
    runtime = Path(tempfile.mkdtemp(prefix="mime-dhcp.", dir=os.environ.get("XDG_RUNTIME_DIR", "/tmp")))
    assert subprocess.run(["pgrep", "-f", "^mime-vmm$"], stdout=subprocess.DEVNULL).returncode == 1
    def run_bwrap(*args, log_name):
        cmd = [
            "bwrap", "--ro-bind", "/", "/", "--dev-bind", "/dev", "/dev", "--proc", "/proc", "--tmpfs", "/tmp",
            "--bind", str(box), str(box),
            "--bind", str(runtime), str(runtime),
            "--tmpfs", "/var/lib",
            "--dir", "/var/lib/dhcpcd",
            "--bind", str(box / "mount/dhcpcd"), "/var/lib/dhcpcd",
            "--tmpfs", "/run/NetworkManager",
            "--dir", "/run/NetworkManager/devices",
            "--bind", str(box / "mount/nm"), "/run/NetworkManager/devices",
            "--tmpfs", "/run/systemd/netif",
            "--dir", "/run/systemd/netif/leases",
            "--bind", str(box / "mount/netd"), "/run/systemd/netif/leases",
            str(BINARY), *map(str, args),
        ]
        env = dict(os.environ)
        env["PIPEWIRE_RUNTIME_DIR"] = os.environ.get("XDG_RUNTIME_DIR", "")
        env["XDG_RUNTIME_DIR"] = str(runtime)
        env["XDG_DATA_HOME"] = str(box / "data")
        env["XDG_STATE_HOME"] = str(box / "state")
        env["XDG_CONFIG_HOME"] = str(box / "config")
        env["XDG_CACHE_HOME"] = str(box / "cache")
        env["VK_DRIVER_FILES"] = "/usr/share/vulkan/icd.d/nvidia_icd.json"
        with (box / log_name).open("wb") as f:
            return subprocess.run(cmd, env=env, stdout=f, stderr=subprocess.STDOUT, timeout=60).returncode

    nm_file = box / "mount/nm" / str(idx)
    netd_file = box / "mount/netd" / str(idx)
    dhcpcd_file = box / "mount/dhcpcd" / f"{iface}.lease"

    booted = False
    results = []
    try:
        rc = run_bwrap("up", log_name="boot.log")
        assert rc == 0, f"boot failed rc={rc}"
        booted = True
        pids = subprocess.run(["pgrep", "-f", "^mime-vmm$"], capture_output=True, text=True).stdout.split()
        vals = [{"pid": p, "exe": os.readlink(f"/proc/{p}/exe"), "sha256": sha(f"/proc/{p}/exe")} for p in pids]
        assert len(vals) == 1 and vals[0]["sha256"] == sha(BINARY), vals
        (box / "binary.json").write_text(json.dumps({"selected": str(BINARY), "sha256": sha(BINARY), "processes": vals}, indent=2) + "\n")

        def run_phase(tag, srv, lease, obt):
            host_rx_before = int(Path(f"/sys/class/net/{iface}/statistics/rx_bytes").read_text().strip())
            host_tx_before = int(Path(f"/sys/class/net/{iface}/statistics/tx_bytes").read_text().strip())
            for arch in ("x64", "x86"):
                pe = TESTDIR / f"batch9c-dhcp-contract-{arch}.exe"
                log_name = f"{tag}-{arch}.log"
                rc = run_bwrap("run", pe, str(idx), srv, str(lease), str(obt), log_name=log_name)
                text = (box / log_name).read_text(errors="replace")
                ok = rc == 0 and "BATCH9C DHCP CONTRACT REGRESSION PASS" in text and "FAIL " not in text
                # Verify counters monotonic vs host sysfs
                host_rx_after = int(Path(f"/sys/class/net/{iface}/statistics/rx_bytes").read_text().strip())
                host_tx_after = int(Path(f"/sys/class/net/{iface}/statistics/tx_bytes").read_text().strip())
                ctr_ok = False
                for line in text.splitlines():
                    if line.startswith("COUNTERS "):
                        _, grx, gtx = line.split()
                        grx, gtx = int(grx), int(gtx)
                        ctr_ok = (host_rx_before <= grx <= host_rx_after + 10485760) and (host_tx_before <= gtx <= host_tx_after + 10485760)
                ok = ok and ctr_ok
                results.append({"phase": tag, "arch": arch, "rc": rc, "ok": ok, "pe_sha": sha(pe), "ctr_ok": ctr_ok})
                print(f"dhcp {tag}-{arch} {'PASS' if ok else 'FAIL'} rc={rc} ctr={ctr_ok}", flush=True)
                assert ok, f"Failed {tag}-{arch}:\n{text}"

        # 1. NetworkManager lease
        nm_file.write_text("dhcp4.dhcp_server_identifier=10.99.1.1\ndhcp4.dhcp_lease_time=3600\ndhcp4.expiry=1800003600\n")
        run_phase("nm-initial", "10.99.1.1", 3600, 1800000000)

        # 2. NetworkManager live renewal/change
        nm_file.write_text("dhcp4.dhcp_server_identifier=10.99.1.2\ndhcp4.dhcp_lease_time=7200\ndhcp4.expiry=1800010000\n")
        run_phase("nm-renewed", "10.99.1.2", 7200, 1800002800)

        # 3. systemd-networkd lease (remove NM file so networkd takes over)
        nm_file.unlink()
        netd_file.write_text("SERVER_ADDRESS=10.99.2.1\nLIFETIME=1800\n")
        run_phase("networkd", "10.99.2.1", 1800, 0)

        # 4. dhcpcd binary BOOTP lease (remove networkd file)
        netd_file.unlink()
        dhcpcd_file.write_bytes(make_bootp_lease("10.99.3.1", 900))
        run_phase("dhcpcd-bootp", "10.99.3.1", 900, 0)

        # 5. Corrupted dhcpcd lease -> falls back cleanly to 0
        dhcpcd_file.write_bytes(b"CORRUPT_NOT_BOOTP_MAGIC" * 15)
        run_phase("dhcpcd-corrupt", "NONE", 0, 0)

        (box / "summary.json").write_text(json.dumps({"iface": iface, "ifindex": idx, "binary_sha": sha(BINARY), "results": results}, indent=2) + "\n")
    finally:
        if booted:
            drc = run_bwrap("down", log_name="down.log")
            assert drc == 0, f"down failed {drc}"

if __name__ == "__main__":
    main()
