from pathlib import Path
import sys,os,subprocess,json,time,hashlib,runpy,datetime
E=Path('/home/wwt/Documents/Codex/2026-12-04/batch-8/work/batch9-evidence');C=E/os.environ.get('MIME_GR_BINARY','9e-device-child-2-bin')/'mime';B=E/os.environ.get('MIME_GR_TESTDIR','9e-full-tests-2');W=E/'isolated-mime.sh'
sha=lambda p:hashlib.sha256(p.read_bytes()).hexdigest()
if len(sys.argv)==1:
 box=E/('9e-gamma-host-'+datetime.datetime.now().strftime('%Y%m%d-%H%M%S')+'-candidate');box.mkdir()
 for n in ['data','cache']:subprocess.run(['cp','-a','--reflink=always',str(E/'compat-baseline'/n),str(box/n)],check=True)
 print(box,flush=True);subprocess.run(['dbus-run-session','--','bash',str(Path(__file__).with_name('9e-private-headless.sh')),str(box),'python3',str(Path(__file__).resolve()),str(box)],check=True)
else:
 box=Path(sys.argv[1]);env=dict(os.environ,MIME_BATCH6_BINARY=str(C));base=['bash',str(W),box.name]
 def call(log,*args):
  with (box/log).open('wb') as f:return subprocess.run(base+list(args),env=env,stdout=f,stderr=subprocess.STDOUT).returncode
 assert subprocess.run(['pgrep','-f','^mime-vmm$'],stdout=subprocess.DEVNULL).returncode==1
 assert call('up.log','up')==0
 try:
  pids=subprocess.check_output(['pgrep','-f','^mime-vmm$'],text=True).split();assert len(pids)==1
  exe=Path('/proc/'+pids[0]+'/exe');assert sha(exe)==sha(C)
  (box/'binary.json').write_text(json.dumps({'path':str(C),'sha':sha(C),'pid':pids[0],'actual':os.readlink(exe)},indent=2))
  rows=[]
  for test in sorted(B.glob('batch9e-gamma-contract-*.exe')):
   logfile=box/(test.stem+'.log');captures=[]
   with logfile.open('wb') as f:
    p=subprocess.Popen(base+['run',str(test)],env=env,stdout=f,stderr=subprocess.STDOUT)
    for phase in ['identity','half','restored']:
     deadline=time.monotonic()+20
     while 'PHASE '+phase not in logfile.read_text(errors='replace') and p.poll() is None and time.monotonic()<deadline:time.sleep(.03)
     assert 'PHASE '+phase in logfile.read_text(errors='replace'),logfile
     time.sleep(.55);out=box/(test.stem+'-'+phase+'.png');subprocess.run([str(E/'go-headless/root/usr/bin/grim'),str(out)],check=True,timeout=10);captures.append(str(out))
    rc=p.wait(timeout=10)
   rows.append({'name':test.stem,'sha':sha(test),'rc':rc,'captures':captures});print(test.stem,rc,flush=True)
  (box/'results.json').write_text(json.dumps(rows,indent=2))
 finally:assert call('down.log','down')==0
