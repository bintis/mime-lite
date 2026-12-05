"""Create independent RSA DER vectors beside the Batch 9C contract PE tests.
Usage: python3 batch9c-contract-fixtures.py OUTPUT_DIRECTORY
The existing server.der fixture is supplied by the loopback TLS server on 18443.
"""
from pathlib import Path
import subprocess, sys, base64
out=Path(sys.argv[1]).resolve();out.mkdir(parents=True,exist_ok=True)
def openssl(*args):
    with (out/'fixture-build.log').open('a') as log:
        subprocess.run(['openssl',*map(str,args)],stdout=log,stderr=log,check=True)
openssl('req','-x509','-newkey','rsa:2048','-nodes','-keyout',out/'cert.key','-out',out/'cert.pem','-days','3','-subj','/CN=gr-contract.test','-set_serial','4660','-addext','basicConstraints=critical,CA:TRUE,pathlen:1','-addext','keyUsage=critical,digitalSignature,keyEncipherment,keyCertSign,cRLSign','-addext','subjectAltName=DNS:gr-contract.test,IP:127.0.0.2,URI:https://gr-contract.test/','-addext','authorityKeyIdentifier=keyid:always,issuer:always')
openssl('req','-new','-newkey','rsa:2048','-nodes','-keyout',out/'leaf.key','-out',out/'leaf2.csr','-subj','/CN=leaf.gr-contract.test')
(out/'leaf2.ext').write_text('basicConstraints=CA:FALSE\nkeyUsage=digitalSignature,keyEncipherment\nextendedKeyUsage=serverAuth\nsubjectAltName=DNS:leaf.gr-contract.test\nauthorityKeyIdentifier=keyid:always,issuer:always\n')
openssl('x509','-req','-in',out/'leaf2.csr','-CA',out/'cert.pem','-CAkey',out/'cert.key','-set_serial','4662','-days','3','-extfile',out/'leaf2.ext','-out',out/'leaf2.pem')
for name in ('cert','leaf2'):
    openssl('x509','-in',out/(name+'.pem'),'-outform','DER','-out',out/(name+'.der'))

(out/"cert.b64").write_bytes(base64.b64encode((out/"cert.der").read_bytes()))
