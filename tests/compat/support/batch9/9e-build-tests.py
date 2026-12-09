from pathlib import Path
import runpy,subprocess,sys,hashlib,json,shutil
R=Path('/home/wwt/Documents/Codex/2026-12-04/batch-8');S=R/'work/mime-upstream-batch9';B=R/'work/mime-upstream-batch9-build';O=R/'work/batch9-evidence'/sys.argv[1];
cases=runpy.run_path(str(S/'tests/compat/run.py'))['CASES']
assert all(n in cases and (S/'tests/compat'/f'{n}.c').is_file() for n in sys.argv[2:]),'unknown test name'
O.mkdir(exist_ok=False)
cases=runpy.run_path(str(S/'tests/compat/run.py'))['CASES'];hashes={}
for name in sys.argv[2:]:
 src=S/'tests/compat'/f'{name}.c';hashes[str(src)]=hashlib.sha256(src.read_bytes()).hexdigest()
 shutil.copy2(src,O/src.name)
 for arch,target in [('x64','x86_64'),('x86','i686')]:
  obj=O/(name+'-'+arch+'.obj');exe=obj.with_suffix('.exe')
  subprocess.run(['clang','--target='+target+'-pc-windows-msvc','-std=c23','-ffreestanding','-fasynchronous-unwind-tables','-fno-stack-protector','-mno-stack-arg-probe','-O1','-I'+str(S/'guest/include'),'-I'+str(S/'guest/rtl'),'-c',str(src),'-o',str(obj)],check=True)
  subprocess.run(['lld-link','/entry:mainCRTStartup','/subsystem:console','/nodefaultlib','/out:'+str(exe),str(obj),*[str(B/'lib'/arch/(n+'.lib')) for n in cases[name]]],check=True)
(O/'source-hashes.json').write_text(json.dumps(hashes,indent=2)+'\n');print(O)
