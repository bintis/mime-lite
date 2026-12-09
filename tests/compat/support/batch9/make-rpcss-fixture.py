from pathlib import Path
import subprocess as s
import sys

OUT = Path(sys.argv[1]).resolve()
BUILD = Path(sys.argv[2]).resolve()
SOURCE = Path(__file__).resolve().parents[2] / "batch9f-rpcss-fixture.c"
INCLUDE = SOURCE.parents[2] / "guest" / "include"
RTL = SOURCE.parents[2] / "guest" / "rtl"
OUT.mkdir(parents=True, exist_ok=True)
for arch, triple, machine in [("x64", "x86_64-pc-windows-msvc", "x64"),
                              ("x86", "i686-pc-windows-msvc", "x86")]:
    obj = OUT / ("batch9f-rpcss-fixture-" + arch + ".obj")
    dll = OUT / ("batch9f-rpcss-fixture-" + arch + ".dll")
    s.run(["clang", "--target=" + triple, "-std=c23", "-ffreestanding", "-fno-stack-protector",
           "-mno-stack-arg-probe", "-O1", "-I", INCLUDE, "-I", RTL, "-c", SOURCE, "-o", obj], check=True)
    s.run(["lld-link", "/dll", "/machine:" + machine, "/entry:DllMain", "/nodefaultlib",
           "/noimplib", "/export:DllGetClassObject", "/export:DllCanUnloadNow",
           "/out:" + str(dll), obj,
           BUILD / "lib" / arch / "ntdll.lib",
           BUILD / "lib" / arch / "kernel32.lib",
           BUILD / "lib" / arch / "advapi32.lib"], check=True)
