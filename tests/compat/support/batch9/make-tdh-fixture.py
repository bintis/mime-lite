from pathlib import Path
import struct,subprocess as s,sys
E=Path(sys.argv[1]).resolve();E.mkdir(parents=True,exist_ok=True)
b=bytearray(320)
def u(at,v):struct.pack_into('<I',b,at,v)
b[:4]=b'CRIM';u(4,len(b));u(12,1);b[16:32]=bytes.fromhex('11223344556677889900112233445566');u(32,36);b[36:40]=b'WEVT';u(48,1);u(56,64);b[64:68]=b'EVNT';u(72,1);struct.pack_into('<H',b,80,7);b[82]=1;u(100,128);b[128:132]=b'TEMP';u(136,3);u(144,160)
b[164]=8;u(176,232);b[184]=1;u(196,248);u(200,2);b[204]=1;struct.pack_into('<H',b,212,2);u(216,264)
for off,name in [(232,'Count'),(248,'Text'),(264,'Names')]:data=(name+'\0').encode('utf-16le');u(off,len(data)+4);b[off+4:off+4+len(data)]=data
(E/'events.bin').write_bytes(b);(E/'fixture.rc').write_text('LANGUAGE 0, 0\n1 WEVT_TEMPLATE "'+str(E/'events.bin')+'"\n')
s.run(['llvm-rc','/fo',str(E/'fixture.res'),str(E/'fixture.rc')],check=True)
for arch,machine in [('x64','x64'),('x86','x86')]:s.run(['lld-link','/dll','/noentry','/machine:'+machine,'/out:'+str(E/('tdh-fixture-'+arch+'.dll')),str(E/'fixture.res')],check=True)
