#!/usr/bin/env python3
"""Private PipeWire fixture verifying 9G dc72d18b:
- Separate playback and recording PipeWire clients per guest process
- Real non-zero PCM audio recording via waveIn from virtual source
- PE FileDescription -> application.name and PE RT_GROUP_ICON -> PNG icon pixels
- Per-process PipeWire client teardown on exit + icon cleanup on VM shutdown
"""
import datetime, hashlib, json, os, struct, subprocess, sys, tempfile, threading, time, wave, zlib
from pathlib import Path

R = Path("/home/wwt/Documents/Codex/2026-12-04/batch-8")
S = R / "work/mime-upstream-batch9"
B = R / "work/mime-upstream-batch9-build"
E = R / "work/batch9-evidence"
BINARY = Path(sys.argv[1]).resolve()

def sha(p): return hashlib.sha256(Path(p).read_bytes()).hexdigest()

def make_ico(path: Path, r: int, g: int, b: int):
    # Minimal valid 32x32 32-bit BGRA Windows ICO file
    w, h = 32, 32
    bih = struct.pack("<IIIHHIIIIII", 40, w, h * 2, 1, 32, 0, w * h * 4, 0, 0, 0, 0)
    px = bytes([b, g, r, 255]) * (w * h)
    and_mask = b"\x00" * (w * h // 8)
    dib = bih + px + and_mask
    ico_hdr = struct.pack("<HHH", 0, 1, 1)
    ico_ent = struct.pack("<BBBBHHII", w, h, 0, 0, 1, 32, len(dib), 22)
    path.write_bytes(ico_hdr + ico_ent + dib)

def build_audio_pe(out_dir: Path, src: Path, name: str, desc: str, rgb, arch: str):
    target = "x86_64-pc-windows-msvc" if arch == "x64" else "i686-pc-windows-msvc"
    ico = out_dir / f"{name}-{arch}.ico"
    rc = out_dir / f"{name}-{arch}.rc"
    res = out_dir / f"{name}-{arch}.res"
    exe = out_dir / f"{name}-{arch}.exe"
    make_ico(ico, *rgb)
    rc.write_text(f"""
1 ICON "{ico}"
1 VERSIONINFO
FILEVERSION 1,0,0,0
PRODUCTVERSION 1,0,0,0
FILEOS 0x40004
FILETYPE 1
BEGIN
  BLOCK "StringFileInfo"
  BEGIN
    BLOCK "040904B0"
    BEGIN
      VALUE "FileDescription", "{desc}"
      VALUE "OriginalFilename", "{name}-{arch}.exe"
    END
  END
  BLOCK "VarFileInfo"
  BEGIN
    VALUE "Translation", 0x409, 1200
  END
END
""")
    subprocess.run(["llvm-rc", "/FO", str(res), str(rc)], check=True)
    subprocess.run([
        "clang", f"--target={target}", "-std=c23", "-fuse-ld=lld",
        "-ffreestanding", "-fno-builtin", "-fno-stack-protector", "-mno-stack-arg-probe", "-O2",
        f"-I{S}/guest/include", f"-I{S}/include", f"-I{S}/guest/rtl",
        str(src), str(res),
        str(B / f"lib/{arch}/kernel32.lib"), str(B / f"lib/{arch}/winmm.lib"),
        "-Wl,/entry:mainCRTStartup,/subsystem:console,/nodefaultlib",
        "-o", str(exe)
    ], check=True)
    return exe

def make_tone_wav(path: Path, seconds: int = 20):
    rate = 48000
    frames = bytearray()
    for i in range(rate * seconds):
        v = 12000 if (i % 109) < 54 else -12000
        frames += struct.pack("<hh", v, v)
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(rate)
        wf.writeframes(bytes(frames))

def decode_png_rgb_sample(png_path: Path):
    data = png_path.read_bytes()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", f"bad PNG magic in {png_path}"
    pos = 8
    idat = bytearray()
    w = h = bd = ct = 0
    while pos + 8 <= len(data):
        ln, typ = struct.unpack_from(">I4s", data, pos)
        chunk = data[pos+8:pos+8+ln]
        pos += 12 + ln
        if typ == b"IHDR":
            w, h, bd, ct = struct.unpack_from(">IIBB", chunk, 0)
        elif typ == b"IDAT":
            idat += chunk
    raw = zlib.decompress(bytes(idat))
    bpp = 4 if ct == 6 else 3
    stride = 1 + w * bpp
    # Check center pixel (filter 0 or simple check: all pixels solid color!)
    row0 = raw[1:1+w*bpp]
    # For solid color icon, pixel 0 has no left neighbor regardless of sub/none filter
    r, g, b = row0[0], row0[1], row0[2]
    a = row0[3] if bpp == 4 else 255
    return w, h, (r, g, b, a)

def pw_clients(pw_env):
    r = subprocess.run(["pw-dump"], env=pw_env, capture_output=True, text=True, timeout=5, check=True)
    objs = json.loads(r.stdout)
    out = []
    for o in objs:
        if o.get("type") == "PipeWire:Interface:Client":
            props = o.get("info", {}).get("props", {})
            out.append({
                "id": o["id"],
                "name": props.get("application.name", ""),
                "binary": props.get("application.process.binary", ""),
                "icon": props.get("application.icon-name", ""),
            })
    return out, objs

def main():
    if "--inside" not in sys.argv:
        stamp = datetime.datetime.now(datetime.timezone(datetime.timedelta(hours=8))).strftime("%Y%m%d-%H%M%S")
        box = E / f"9e-pipewire-{stamp}-candidate"
        box.mkdir()
        for p in ("data", "cache"):
            subprocess.run(["cp", "-a", "--reflink=always", str(E / "compat-baseline" / p), str(box / p)], check=True)
        for d in ("state", "config", "pw", "bin-pe"):
            (box / d).mkdir(parents=True, exist_ok=True)
        print("BOX", box, flush=True)
        subprocess.run(["dbus-run-session", "--", "bash", str(E / "private-wayland.sh"), str(box),
                        "python3", str(Path(__file__).resolve()), str(BINARY), "--inside", str(box)],
                       check=True)
        return

    box = Path(sys.argv[sys.argv.index("--inside") + 1])
    pw_dir = Path(tempfile.mkdtemp(prefix="pw9g.", dir="/tmp"))
    runtime = Path(tempfile.mkdtemp(prefix="mime-pw.", dir=os.environ.get("XDG_RUNTIME_DIR", "/tmp")))
    assert subprocess.run(["pgrep", "-f", "^mime-vmm$"], stdout=subprocess.DEVNULL).returncode == 1

    # Build PEs with custom icons and FileDescriptions
    pe_dir = box / "bin-pe"
    pes = {}
    for arch in ("x64", "x86"):
        pes[("play", arch)] = build_audio_pe(pe_dir, S / "tests/compat/batch9g-pw-play.c", "pwplay", f"Mime Play Client {arch}", (220, 40, 40), arch)
        pes[("rec", arch)] = build_audio_pe(pe_dir, S / "tests/compat/batch9g-pw-rec.c", "pwrec", f"Mime Record Client {arch}", (40, 60, 230), arch)

    # Start private PipeWire daemon
    pw_conf = pw_dir / "pw.conf"
    pw_conf.write_text("""
context.properties = {
  core.daemon = true
  core.name = pipewire-0
  default.clock.rate = 48000
  default.clock.quantum = 1024
  support.dbus = false
}
context.spa-libs = {
  audio.convert.* = audioconvert/libspa-audioconvert
  support.* = support/libspa-support
}
context.modules = [
  { name = libpipewire-module-protocol-native }
  { name = libpipewire-module-access }
  { name = libpipewire-module-client-node }
  { name = libpipewire-module-client-device }
  { name = libpipewire-module-adapter }
  { name = libpipewire-module-metadata }
  { name = libpipewire-module-link-factory }
  { name = libpipewire-module-spa-node-factory }
  { name = libpipewire-module-session-manager }
]
context.objects = [
  { factory = spa-node-factory
    args = { factory.name = support.node.driver node.name = Dummy-Driver priority.driver = 20000 }
  }
  { factory = adapter
    args = {
      factory.name = support.null-audio-sink
      node.name = "mime_null_sink"
      node.description = "Mime Null Sink"
      media.class = "Audio/Sink"
      object.linger = true
      audio.position = [ FL FR ]
      audio.rate = 48000
      audio.channels = 2
    }
  }
  { factory = adapter
    args = {
      factory.name = support.null-audio-sink
      node.name = "mime_null_source"
      node.description = "Mime Null Source"
      media.class = "Audio/Source/Virtual"
      object.linger = true
      audio.position = [ FL FR ]
      audio.rate = 48000
      audio.channels = 2
    }
  }
]
""")
    pw_env = dict(os.environ, PIPEWIRE_RUNTIME_DIR=str(pw_dir), XDG_RUNTIME_DIR=str(pw_dir), PIPEWIRE_REMOTE="pipewire-0")
    pw_proc = subprocess.Popen(["pipewire", "-c", str(pw_conf)], env=pw_env,
                               stdout=(box / "pw.log").open("wb"), stderr=subprocess.STDOUT)
    wp_cfg_dir = pw_dir / "wp-cfg/wireplumber/wireplumber.conf.d"
    wp_cfg_dir.mkdir(parents=True, exist_ok=True)
    (wp_cfg_dir / "99-no-hw.conf").write_text("""
wireplumber.profiles = {
  main = {
    monitor.alsa = disabled
    monitor.bluez = disabled
    monitor.v4l2 = disabled
    monitor.libcamera = disabled
    hardware.audio = disabled
    hardware.bluetooth = disabled
    hardware.video-capture = disabled
  }
}
""")
    wp_env = dict(pw_env, XDG_CONFIG_HOME=str(pw_dir / "wp-cfg"), XDG_STATE_HOME=str(pw_dir / "wp-state"))
    wp_proc = None
    wav = pw_dir / "tone.wav"
    make_tone_wav(wav, seconds=25)
    tone_proc = None
    linker_stop = threading.Event()

    def auto_linker():
        linked = set()
        while not linker_stop.is_set():
            try:
                _, objs = pw_clients(pw_env)
                ports = {}
                nodes = {}
                for o in objs:
                    if o.get("type") == "PipeWire:Interface:Node":
                        p = o.get("info", {}).get("props", {})
                        nodes[o["id"]] = (p.get("node.name", ""), p.get("media.class", ""))
                    elif o.get("type") == "PipeWire:Interface:Port":
                        p = o.get("info", {}).get("props", {})
                        ports.setdefault((int(p.get("node.id", -1)), p.get("port.direction", ""), p.get("audio.channel", "")), o["id"])
                src_node = next((nid for nid, (nm, _) in nodes.items() if nm == "mime_null_source"), None)
                sink_node = next((nid for nid, (nm, _) in nodes.items() if nm == "mime_null_sink"), None)
                for nid, (nm, mc) in nodes.items():
                    if mc == "Stream/Output/Audio" and sink_node:
                        target = src_node if "pw-play" in nm or "tone" in nm else sink_node
                        for ch in ("FL", "FR"):
                            p_out = ports.get((nid, "out", ch))
                            p_in = ports.get((target, "in", ch))
                            if p_out and p_in and (p_out, p_in) not in linked:
                                subprocess.run(["pw-link", str(p_out), str(p_in)], env=pw_env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                                linked.add((p_out, p_in))
                    elif mc == "Stream/Input/Audio" and src_node:
                        for ch in ("FL", "FR"):
                            p_out = ports.get((src_node, "out", ch))
                            p_in = ports.get((nid, "in", ch))
                            if p_out and p_in and (p_out, p_in) not in linked:
                                subprocess.run(["pw-link", str(p_out), str(p_in)], env=pw_env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                                linked.add((p_out, p_in))
            except Exception:
                pass
            time.sleep(0.15)

    def mime_env():
        env = dict(os.environ)
        env["PIPEWIRE_RUNTIME_DIR"] = str(pw_dir)
        env["PIPEWIRE_REMOTE"] = "pipewire-0"
        env["XDG_RUNTIME_DIR"] = str(runtime)
        env["XDG_DATA_HOME"] = str(box / "data")
        env["XDG_STATE_HOME"] = str(box / "state")
        env["XDG_CONFIG_HOME"] = str(box / "config")
        env["XDG_CACHE_HOME"] = str(box / "cache")
        env["VK_DRIVER_FILES"] = "/usr/share/vulkan/icd.d/nvidia_icd.json"
        return env

    def run_mime(*args, log_name):
        with (box / log_name).open("wb") as f:
            return subprocess.run([str(BINARY), *map(str, args)], env=mime_env(), stdout=f, stderr=subprocess.STDOUT, timeout=60).returncode

    booted = False
    summary = {"binary_sha": sha(BINARY), "arches": {}}
    try:
        time.sleep(0.5)
        assert (pw_dir / "pipewire-0").exists(), "private pipewire socket did not appear"
        wp_proc = subprocess.Popen(["wireplumber"], env=wp_env,
                                   stdout=(box / "wp.log").open("wb"), stderr=subprocess.STDOUT)
        time.sleep(1.0)
        tone_proc = subprocess.Popen(["pw-play", "--target", "mime_null_source", str(wav)], env=pw_env,
                                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        lt = threading.Thread(target=auto_linker, daemon=True)
        lt.start()

        assert run_mime("up", log_name="boot.log") == 0, "mime up failed"
        booted = True
        pids = subprocess.run(["pgrep", "-f", "^mime-vmm$"], capture_output=True, text=True).stdout.split()
        vals = [{"pid": p, "exe": os.readlink(f"/proc/{p}/exe"), "sha256": sha(f"/proc/{p}/exe")} for p in pids]
        assert len(vals) == 1 and vals[0]["sha256"] == sha(BINARY), vals
        (box / "binary.json").write_text(json.dumps({"selected": str(BINARY), "sha256": sha(BINARY), "processes": vals}, indent=2) + "\n")

        guest_tmp = box / "data/mime/drive_c/Users/wwt/AppData/Local/Temp"
        guest_tmp.mkdir(parents=True, exist_ok=True)
        icon_files_seen = []

        for arch in ("x64", "x86"):
            # Copy PEs to C:\Users\wwt\AppData\Local\Temp so host_file resolves them cleanly with PE resources
            play_g = guest_tmp / f"pwplay-{arch}.exe"
            rec_g = guest_tmp / f"pwrec-{arch}.exe"
            play_g.write_bytes(pes[("play", arch)].read_bytes())
            rec_g.write_bytes(pes[("rec", arch)].read_bytes())

            play_rdy = guest_tmp / f"play-{arch}.rdy"
            play_stp = guest_tmp / f"play-{arch}.stp"
            rec_rdy = guest_tmp / f"rec-{arch}.rdy"
            rec_stp = guest_tmp / f"rec-{arch}.stp"
            for f in (play_rdy, play_stp, rec_rdy, rec_stp):
                if f.exists(): f.unlink()

            p_play = subprocess.Popen(
                [str(BINARY), "run", f"C:\\Users\\wwt\\AppData\\Local\\Temp\\pwplay-{arch}.exe",
                 f"C:\\Users\\wwt\\AppData\\Local\\Temp\\play-{arch}.rdy", f"C:\\Users\\wwt\\AppData\\Local\\Temp\\play-{arch}.stp"],
                env=mime_env(), stdout=(box / f"play-{arch}.log").open("wb"), stderr=subprocess.STDOUT)
            p_rec = subprocess.Popen(
                [str(BINARY), "run", f"C:\\Users\\wwt\\AppData\\Local\\Temp\\pwrec-{arch}.exe",
                 f"C:\\Users\\wwt\\AppData\\Local\\Temp\\rec-{arch}.rdy", f"C:\\Users\\wwt\\AppData\\Local\\Temp\\rec-{arch}.stp"],
                env=mime_env(), stdout=(box / f"rec-{arch}.log").open("wb"), stderr=subprocess.STDOUT)

            for _ in range(100):
                if play_rdy.exists() and rec_rdy.exists():
                    break
                time.sleep(0.1)
            assert play_rdy.exists() and rec_rdy.exists(), f"{arch} clients did not reach ready"
            time.sleep(0.6)

            # 1. Both clients present in private PipeWire simultaneously with distinct names + icons
            clients_both, _ = pw_clients(pw_env)
            play_c = [c for c in clients_both if c["name"] == f"Mime Play Client {arch}"]
            rec_c = [c for c in clients_both if c["name"] == f"Mime Record Client {arch}"]
            assert len(play_c) == 1 and len(rec_c) == 1, f"{arch} expected both clients, got {clients_both}"
            assert play_c[0]["id"] != rec_c[0]["id"], "distinct client ids"
            assert play_c[0]["icon"].startswith("mime-audio-") and rec_c[0]["icon"].startswith("mime-audio-"), (play_c, rec_c)

            # 2. Verify icon PNG files & exact RGB pixels
            icon_root = box / "data/icons/hicolor"
            play_png = list(icon_root.rglob(f"{play_c[0]['icon']}.png"))
            rec_png = list(icon_root.rglob(f"{rec_c[0]['icon']}.png"))
            assert len(play_png) == 1 and len(rec_png) == 1, (play_png, rec_png)
            icon_files_seen.extend([play_png[0], rec_png[0]])
            pw_dim = decode_png_rgb_sample(play_png[0])
            rw_dim = decode_png_rgb_sample(rec_png[0])
            assert pw_dim[0] == 32 and pw_dim[2][:3] == (220, 40, 40), f"play icon pixel mismatch {pw_dim}"
            assert rw_dim[0] == 32 and rw_dim[2][:3] == (40, 60, 230), f"rec icon pixel mismatch {rw_dim}"

            # 3. Stop play client ONLY -> verify play client disappears while rec client stays alive!
            play_stp.write_text("STOP\n")
            assert p_play.wait(timeout=20) == 0, (box / f"play-{arch}.log").read_text()
            time.sleep(0.5)
            clients_after_play, _ = pw_clients(pw_env)
            assert not any(c["name"] == f"Mime Play Client {arch}" for c in clients_after_play), f"play client leaked: {clients_after_play}"
            assert any(c["name"] == f"Mime Record Client {arch}" for c in clients_after_play), f"rec client disappeared early: {clients_after_play}"

            # 4. Stop rec client -> verify real non-zero recorded PCM & rec client disappears!
            rec_stp.write_text("STOP\n")
            assert p_rec.wait(timeout=20) == 0, (box / f"rec-{arch}.log").read_text()
            rec_txt = (box / f"rec-{arch}.log").read_text()
            assert "BATCH9G PW REC PASS" in rec_txt and "FAIL " not in rec_txt, rec_txt
            time.sleep(0.5)
            clients_after_both, _ = pw_clients(pw_env)
            assert not any(c["name"] == f"Mime Record Client {arch}" for c in clients_after_both), f"rec client leaked: {clients_after_both}"

            summary["arches"][arch] = {
                "play_client": play_c[0], "rec_client": rec_c[0],
                "play_icon_px": pw_dim, "rec_icon_px": rw_dim,
                "per_process_cleanup": True, "real_pcm_recorded": True,
            }
            print(f"pipewire 9G-{arch} PASS play_px={pw_dim[2]} rec_px={rw_dim[2]}", flush=True)

        # Shutdown VM -> verify icon PNG cleanup!
        assert run_mime("down", log_name="down.log") == 0
        booted = False
        remaining_icons = [str(p) for p in icon_files_seen if p.exists()]
        assert not remaining_icons, f"icon PNGs not cleaned on shutdown: {remaining_icons}"
        summary["shutdown_icon_cleanup"] = True
        (box / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
        print("PIPEWIRE 9G FULL VERIFICATION PASS", flush=True)
    finally:
        linker_stop.set()
        if booted:
            run_mime("down", log_name="down.log")
        if tone_proc:
            tone_proc.terminate()
            try: tone_proc.wait(3)
            except Exception: tone_proc.kill()
        if wp_proc:
            wp_proc.terminate()
            try: wp_proc.wait(3)
            except Exception: wp_proc.kill()
        pw_proc.terminate()
        try: pw_proc.wait(3)
        except Exception: pw_proc.kill()

if __name__ == "__main__":
    main()
