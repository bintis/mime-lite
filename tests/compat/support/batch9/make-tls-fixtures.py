import sys
from pathlib import Path
import subprocess as s
E=Path(sys.argv[1]).resolve();E.mkdir(exist_ok=True)
def run(*a):s.run(['openssl',*a],cwd=E,check=True,stdout=s.DEVNULL,stderr=s.DEVNULL)
run('req','-x509','-newkey','rsa:2048','-nodes','-keyout','ca.key','-out','ca.pem','-days','3','-subj','/CN=Batch9 Controlled Root')
for n in ['localhost','client-a','client-b']:
 run('req','-new','-newkey','rsa:2048','-nodes','-keyout',n+'.key','-out',n+'.csr','-subj','/CN='+n)
 (E/(n+'.ext')).write_text('basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature,keyEncipherment\nextendedKeyUsage='+('serverAuth\nsubjectAltName=DNS:localhost' if n=='localhost' else 'clientAuth')+'\n')
 run('x509','-req','-in',n+'.csr','-CA','ca.pem','-CAkey','ca.key','-CAcreateserial','-out',n+'.pem','-days','3','-extfile',n+'.ext')
 if n!='localhost':run('pkcs12','-export','-inkey',n+'.key','-in',n+'.pem','-out',n+'.pfx','-passout','pass:batch9-fixture','-keypbe','PBE-SHA1-3DES','-certpbe','PBE-SHA1-3DES','-macalg','sha1')
run('x509','-in','ca.pem','-outform','DER','-out','client-root.der')
print('Created controlled test CA and two client identities.')
