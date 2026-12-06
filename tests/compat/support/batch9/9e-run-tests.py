#!/usr/bin/env python3
import csv,datetime,hashlib,json,os,shutil,subprocess,sys,time
from pathlib import Path
E=Path('/home/wwt/Documents/Codex/2026-12-04/batch-8/work/batch9-evidence')
B=E/os.environ.get('MIME_GR_TESTDIR','9c-testbuild12'); W=E/'isolated-mime.sh'; C=E/os.environ.get('MIME_GR_BINARY','9c-vault-fix-bin')/'mime'; OLD=E/'baseline-bin/mime'
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def call(box,binary,log,*args,timeout=60):
 env=dict(os.environ,MIME_BATCH6_BINARY=str(binary))
 if log.startswith('cp932-'):
  env['MIME_LOCALE']='ja-JP'
 with (box/log).open('wb') as f:return subprocess.run(['bash',str(W),box.name,*map(str,args)],env=env,stdout=f,stderr=subprocess.STDOUT,timeout=timeout).returncode
def identity(box,binary,phase):
 pids=subprocess.run(['pgrep','-f','^mime-vmm$'],capture_output=True,text=True).stdout.split()
 values=[{'pid':p,'exe':os.readlink('/proc/'+p+'/exe'),'sha256':sha(Path('/proc/'+p+'/exe'))} for p in pids]
 assert len(values)==1 and values[0]['sha256']==sha(binary),values
 (box/(phase+'-binary.json')).write_text(json.dumps({'selected':str(binary),'sha256':sha(binary),'processes':values},indent=2)+'\n')
def phase(box,binary,name,files,args=()):
 assert files, "No PE tests; refusing empty run"
 assert (B/'source-hashes.json').is_file(), 'Incomplete test build'
 assert subprocess.run(['pgrep','-f','^mime-vmm$'],stdout=subprocess.DEVNULL).returncode==1
 rows=[];booted=False
 try:
  assert call(box,binary,name+'-boot.log','up')==0
  booted=True;identity(box,binary,name)
  with (box/(name+'-results.tsv')).open('w') as out:
   wr=csv.writer(out,delimiter='\t');wr.writerow(['name','status','rc','duration_ms','binary_sha256','test_sha256'])
   for f in files:
    start=time.monotonic();log=name+'-'+f.stem+'.log'
    admin=['--admin'] if f.stem.startswith(('batch9e-keyboard-foreground-contract-', 'batch9e-color-contract-', 'batch8e-io-','msi-component-catalog-','batch9c-registry-backup-','batch9c-registry-tags-','batch9c-dpapi-system-','batch9d-msi-contract-','batch9f-tdh-','batch9f-etw-','batch9f-web-diagnostics-','batch9-wave2-','batch9b-vbscript-', 'batch9d-actxprxy-contract-', 'batch9f-harderror-box-', 'batch9f-rpcss-contract-')) else []
    try:rc=call(box,binary,log,'run',*admin,f,*args)
    except subprocess.TimeoutExpired:rc=124
    lines=(box/log).read_text(errors='replace').splitlines()
    ok=rc==0 and any('REGRESSION PASS' in t or t.strip().endswith(': PASS') or t.strip()=='MSVCRT POSITIONAL PRINTF PASS' or 'window-maximize-workarea summary: failures=0' in t for t in lines) and not any(t.startswith('FAIL ') for t in lines)
    row=[f.stem,'PASS' if ok else 'TIMEOUT' if rc==124 else 'FAIL',rc,round((time.monotonic()-start)*1000),sha(binary),sha(f)];rows.append(row);wr.writerow(row);out.flush();print(name,*row[:3],flush=True)
 finally:
  if booted:
   rc=call(box,binary,name+'-down.log','down',timeout=60)
   assert rc==0,('normal shutdown',rc)
   if (box/'state/mime/vmm.log').exists():shutil.copy2(box/'state/mime/vmm.log',box/(name+'-vmm.log'))
 return rows
if sys.argv[1]=='inside':
 box=Path(sys.argv[2]);mode=sys.argv[3]
 files=sorted(B.glob('batch9c-*.exe' if mode=='clean' else '*.exe'))
 if mode=='cp932':phase(box,C,mode,[p for p in files if p.name.startswith(('batch9e-callproc-contract-','batch9e-message-contract-'))])
 elif mode in ('clean','full','contracts'):phase(box,C,mode,[p for p in files if not p.name.startswith(('batch9c-internet-defaults-','batch9e-keyboard-device-switch-','batch9e-gamma-contract-','batch9e-callproc-contract-','batch9e-message-contract-'))])
 elif mode=='fresh-registry':
  files=sorted(B.glob('batch9c-internet-defaults-*.exe'))
  phase(box,C,mode,files,['fresh'])
 elif mode=='seed':
  files=sorted(B.glob('batch9c-internet-defaults-*.exe'))
  rows=phase(box,OLD,'seed',files,['seed']);assert all(r[1]=='PASS' for r in rows)
  phase(box,C,'read',files)
else:
 stamp=datetime.datetime.now(datetime.timezone(datetime.timedelta(hours=8))).strftime('%Y%m%d-%H%M%S')
 for mode in sys.argv[1:]:
  box=E/('9e-'+os.environ.get('MIME_9E_LABEL','contracts')+'-'+mode+'-'+stamp+'-candidate');box.mkdir()
  for p in ('data','cache'):subprocess.run(['cp','-a','--reflink=always',str(E/'compat-baseline'/p),str(box/p)],check=True)
  if mode=='fresh-registry':
   journal=box/'data/mime/drive_c/Windows/System32/config/registry.journal'
   journal.rename(box/'template-registry.journal')
  (box/'input.json').write_text(json.dumps({'mode':mode,'base':str(E/'compat-baseline'),'candidate_sha':sha(C),'baseline_sha':sha(OLD),'testbuild':str(B)},indent=2)+'\n')
  (box/'fixture-manifest.json').write_text(json.dumps({str(p.relative_to(B)):sha(p) for p in sorted(B.rglob('*')) if p.is_file()},indent=2)+'\n')
  print('BOX',box,flush=True)
  subprocess.run(['dbus-run-session','--','bash',str(E/'private-wayland.sh'),str(box),'python3',str(Path(__file__).resolve()),'inside',str(box),mode],check=True)
