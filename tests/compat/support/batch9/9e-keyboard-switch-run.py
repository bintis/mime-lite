from pathlib import Path
import sys,os,subprocess,json,time,hashlib,datetime,shutil
E=Path('/home/wwt/Documents/Codex/2026-12-04/batch-8/work/batch9-evidence');C=E/os.environ.get('MIME_GR_BINARY','9e-clip-locale-key-override-1-bin')/'mime';B=E/os.environ.get('MIME_GR_TESTDIR','9e-keyboard-switch-tests-4');W=E/'isolated-mime.sh';sha=lambda p:hashlib.sha256(p.read_bytes()).hexdigest()
if len(sys.argv)==1:
 box=E/('9e-keyboard-hardware-'+datetime.datetime.now().strftime('%Y%m%d-%H%M%S')+'-candidate');box.mkdir()
 for n in ['data','cache']:subprocess.run(['cp','-a','--reflink=always',str(E/'compat-baseline'/n),str(box/n)],check=True)
 source=Path(__file__).resolve().parent
 inputs=[source/'9e-virtual-key.c',source/'virtual-keyboard.c',source/'virtual-keyboard.h']
 injector=box/'9e-virtual-key'
 subprocess.run(['cc','-O2',str(inputs[0]),str(inputs[1]),'-lwayland-client','-lxkbcommon','-o',str(injector)],check=True)
 fixtures={p.name:sha(p) for p in B.iterdir() if p.is_file()}
 fixtures.update({str(p):sha(p) for p in [*inputs,injector]})
 (box/'fixtures.json').write_text(json.dumps(fixtures,indent=2));print(box,flush=True)
 subprocess.run(['dbus-run-session','--','bash',str(Path(__file__).with_name('9e-private-headless.sh')),str(box),'python3',str(Path(__file__).resolve()),str(box)],check=True)
else:
 box=Path(sys.argv[1]);env=dict(os.environ,MIME_BATCH6_BINARY=str(C));base=['bash',str(W),box.name]
 def call(log,*args):
  with (box/log).open('wb') as f:return subprocess.run(base+list(args),env=env,stdout=f,stderr=subprocess.STDOUT).returncode
 assert subprocess.run(['pgrep','-f','^mime-vmm$'],stdout=subprocess.DEVNULL).returncode==1
 assert call('up.log','up')==0
 try:
  pids=subprocess.check_output(['pgrep','-f','^mime-vmm$'],text=True).split();assert len(pids)==1;exe=Path('/proc/'+pids[0]+'/exe');assert sha(exe)==sha(C)
  (box/'binary.json').write_text(json.dumps({'path':str(C),'sha':sha(C),'pid':pids[0],'actual':os.readlink(exe)},indent=2));rows=[]
  for test in sorted(B.glob('batch9e-keyboard-device-switch-'+os.environ.get('MIME_SWITCH_ARCH','*')+'.exe')):
   logfile=box/(test.stem+'.log')
   with logfile.open('wb') as f:
    p=subprocess.Popen(base+['run','--admin',str(test)],env=env,stdout=f,stderr=subprocess.STDOUT)
    deadline=time.monotonic()+15
    while 'READY PHYSICAL KEY' not in logfile.read_text(errors='replace') and p.poll() is None and time.monotonic()<deadline:time.sleep(.03)
    assert 'READY PHYSICAL KEY' in logfile.read_text(errors='replace')
    time.sleep(.4)
    focus=subprocess.run([str(E/'go-headless/root/usr/bin/swaymsg'),'[title="9E physical keyboard switch"] focus'],capture_output=True,text=True);(box/(test.stem+'-focus.json')).write_text(focus.stdout+focus.stderr)
    (box/(test.stem+'-tree.json')).write_text(subprocess.check_output([str(E/'go-headless/root/usr/bin/swaymsg'),'-t','get_tree'],text=True))
    phases=[('READY PHYSICAL KEY',['30']),('READY KOREAN KEYS',['100','97']),('READY OVERRIDE KEY',['30']),('READY UNMATCHED KEY',['30']),('READY JAPANESE FUNCTION KEYS',['41','41']),('READY DESCRIPTOR KEY',['30'])]
    with subprocess.Popen([str(box/'9e-virtual-key'),'-'],stdin=subprocess.PIPE,text=True) as injector:
     for marker,keys in phases:
      deadline=time.monotonic()+12
      while marker not in logfile.read_text(errors='replace') and p.poll() is None and time.monotonic()<deadline:time.sleep(.025)
      assert marker in logfile.read_text(errors='replace'),marker
      injector.stdin.write('\n'.join(keys)+'\n');injector.stdin.flush()
     injector.stdin.close();injector.wait(timeout=10)
    rc=p.wait(timeout=15)
   rows.append({'name':test.stem,'sha':sha(test),'rc':rc});print(test.stem,rc,flush=True)
  (box/'results.json').write_text(json.dumps(rows,indent=2))
 finally:
  assert call('down.log','down')==0
  shutil.copy2(box/'state/mime/vmm.log',box/'vmm.log')
