import sys
from pathlib import Path
import subprocess as s,struct
E=Path(sys.argv[1]).resolve()
def tlv(data,pos=0):
 tag=data[pos];n=data[pos+1];start=pos+2
 if n&128:count=n&127;n=int.from_bytes(data[start:start+count],'big');start+=count
 return tag,data[start:start+n],start+n
for name in ['client-a','client-b']:
 der=s.check_output(['openssl','rsa','-in',str(E/(name+'.key')),'-traditional','-outform','DER'],stderr=s.DEVNULL)
 tag,body,end=tlv(der);assert tag==48 and end==len(der)
 ints=[];pos=0
 while pos<len(body):
  tag,value,pos=tlv(body,pos);assert tag==2;ints.append(int.from_bytes(value,'big'))
 version,n,e,d,p,q,dp,dq,iq=ints;assert version==0
 def b(i,count):return i.to_bytes(count,'big')
 mod=(n.bit_length()+7)//8;prime=mod//2;eb=b(e,(e.bit_length()+7)//8)
 (E/(name+'.blob')).write_bytes(struct.pack('<6I',0x33415352,mod*8,len(eb),mod,prime,prime)+eb+b(n,mod)+b(p,prime)+b(q,prime)+b(dp,prime)+b(dq,prime)+b(iq,prime)+b(d,mod))
 s.run(['openssl','x509','-in',str(E/(name+'.pem')),'-outform','DER','-out',str(E/(name+'.der'))],check=True)
