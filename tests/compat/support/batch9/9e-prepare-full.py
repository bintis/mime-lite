from pathlib import Path
import shutil,hashlib,json,runpy
E=Path('/home/wwt/Documents/Codex/2026-12-04/batch-8/work/batch9-evidence');S=E.parent/'mime-upstream-batch9';B=E/'9e-full-tests-2'
fixtures={}
for directory in ['gr-testbuild-full','gr-contract-fixtures','9e-font-names-tests-1','9e-mapper-default-tests-1','9e-menu-extra-tests-5']:
 for p in (E/directory).iterdir():
  if not p.is_file() or p.suffix not in ('.ttf','.otf','.fon','.fnt','.der','.pem','.b64','.blob','.dll') or p.name.startswith('exit-critical-section-'):continue
  dest=B/p.name
  if dest.exists() and hashlib.sha256(dest.read_bytes()).hexdigest()!=hashlib.sha256(p.read_bytes()).hexdigest():
   if p.name.startswith('variable'):continue
   raise Exception(('conflicting fixture',p.name))
  shutil.copy2(p,dest);fixtures[p.name]=str(p)
cases=runpy.run_path(str(S/'tests/compat/run.py'))['CASES'];actual={p.name for p in B.glob('*.exe')};expected={n+'-'+a+'.exe' for n in cases for a in ['x64','x86']};baseline={p.name for p in (E/'gr-testbuild-full').glob('*.exe')};assert actual==expected and baseline<=actual,(expected-actual,baseline-actual)
(B/'source-hashes.json').write_text(json.dumps({str(S/'tests/compat'/f'{n}.c'):hashlib.sha256((S/'tests/compat'/f'{n}.c').read_bytes()).hexdigest() for n in cases},indent=2))
(B/'fixture-origins.json').write_text(json.dumps(fixtures,indent=2));(B/'suite-set.json').write_text(json.dumps({'baseline':sorted(baseline),'current':sorted(actual),'added':sorted(actual-baseline),'missing':sorted(baseline-actual)},indent=2));print('PE',len(actual),'baseline',len(baseline),'added',len(actual-baseline),'fixtures',len(fixtures))
