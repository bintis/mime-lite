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

# Full 6-type SAN fixture (email, DNS, IPv4, IPv6, URI, dirName, UPN) for 99078e66
(out/'san_all.cnf').write_text("""[req]
distinguished_name = dn
x509_extensions = v3_ext
prompt = no
[dn]
CN = san-all.test
[v3_ext]
basicConstraints = critical, CA:FALSE
keyUsage = critical, digitalSignature, nonRepudiation, keyEncipherment, dataEncipherment, keyAgreement
extendedKeyUsage = 1.3.6.1.5.5.7.3.1, 1.3.6.1.5.5.7.3.2
subjectAltName = @alt_names
[alt_names]
email.1 = alice@san.test
DNS.1 = san-all.test
IP.1 = 127.0.0.2
IP.2 = 2001:db8::1
URI.1 = https://san-all.test/path
dirName.1 = dir_sect
otherName.1 = 1.3.6.1.4.1.311.20.2.3;UTF8:alice@corp.test
[dir_sect]
CN = DirTest
O = MimeOrg
""")
openssl('req','-x509','-newkey','rsa:2048','-nodes','-keyout',out/'san_all.key','-out',out/'san_all.pem','-days','3','-set_serial','4665','-config',out/'san_all.cnf')
openssl('x509','-in',out/'san_all.pem','-outform','DER','-out',out/'san_all.der')

# Cross-signed issuer hierarchy for 473e1614:
# RootA (self-signed), CrossCA_Self (self-signed with key K, serial 0x2002),
# CrossCA_ByA (same subject & key K, signed by RootA, serial 0x1001),
# CrossCA_Expired (same subject & key K, signed by RootA, expired, serial 0x1003),
# CrossLeaf (signed by CrossCA key K).
openssl('req','-x509','-newkey','rsa:2048','-nodes','-keyout',out/'cross_root_a.key','-out',out/'cross_root_a.pem','-days','30','-subj','/CN=CrossRootA','-set_serial','0x1000','-addext','basicConstraints=critical,CA:TRUE','-addext','keyUsage=critical,keyCertSign,cRLSign','-addext','subjectKeyIdentifier=hash')
openssl('genrsa','-out',out/'cross_ca.key','2048')
openssl('req','-new','-key',out/'cross_ca.key','-out',out/'cross_ca.csr','-subj','/CN=CrossCA')
(out/'cross_ca.ext').write_text('basicConstraints=critical,CA:TRUE\nkeyUsage=critical,keyCertSign,cRLSign\nsubjectKeyIdentifier=hash\nauthorityKeyIdentifier=keyid:always\n')
openssl('x509','-req','-in',out/'cross_ca.csr','-signkey',out/'cross_ca.key','-set_serial','0x2002','-days','30','-extfile',out/'cross_ca.ext','-out',out/'cross_ca_self.pem')
openssl('x509','-req','-in',out/'cross_ca.csr','-CA',out/'cross_root_a.pem','-CAkey',out/'cross_root_a.key','-set_serial','0x1001','-days','30','-extfile',out/'cross_ca.ext','-out',out/'cross_ca_by_a.pem')
# Expired cross-signed CA (notBefore/notAfter in past via ca or faketime-free openssl -days? openssl ca supports -startdate/-enddate!)
(out/'ca_db').mkdir(exist_ok=True)
(out/'ca_db/index.txt').write_text('')
(out/'ca_db/serial').write_text('1003\n')
(out/'ca_exp.cnf').write_text(f"""[ca]
default_ca = ca_def
[ca_def]
dir = {out/'ca_db'}
database = $dir/index.txt
new_certs_dir = $dir
serial = $dir/serial
default_md = sha256
policy = pol
x509_extensions = ext
[pol]
commonName = supplied
[ext]
basicConstraints = critical, CA:TRUE
keyUsage = critical, keyCertSign, cRLSign
subjectKeyIdentifier = hash
authorityKeyIdentifier = keyid:always
""")
openssl('ca','-batch','-config',out/'ca_exp.cnf','-cert',out/'cross_root_a.pem','-keyfile',out/'cross_root_a.key','-in',out/'cross_ca.csr','-out',out/'cross_ca_expired.pem','-startdate','20200101000000Z','-enddate','20200102000000Z')
openssl('req','-new','-newkey','rsa:2048','-nodes','-keyout',out/'cross_leaf.key','-out',out/'cross_leaf.csr','-subj','/CN=crossleaf.test')
(out/'cross_leaf.ext').write_text('basicConstraints=CA:FALSE\nkeyUsage=digitalSignature,keyEncipherment\nsubjectKeyIdentifier=hash\nauthorityKeyIdentifier=keyid:always\n')
openssl('x509','-req','-in',out/'cross_leaf.csr','-CA',out/'cross_ca_self.pem','-CAkey',out/'cross_ca.key','-set_serial','0x3001','-days','10','-extfile',out/'cross_leaf.ext','-out',out/'cross_leaf.pem')
for name in ('cross_root_a','cross_ca_self','cross_ca_by_a','cross_ca_expired','cross_leaf'):
    openssl('x509','-in',out/(name+'.pem'),'-outform','DER','-out',out/(name+'.der'))
