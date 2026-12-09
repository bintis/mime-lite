import http.server,threading,time,json,gzip,sys
from pathlib import Path
E=Path(sys.argv[1]).resolve();E.mkdir(parents=True,exist_ok=True)
LOCK=threading.Lock()
CACHE_HITS={'counter':0,'etag':0,'nocache':0}
class Handler(http.server.BaseHTTPRequestHandler):
 def log_message(self,*a):pass
 def do_POST(self):self.handle_request(True)
 def do_GET(self):self.handle_request(False)
 def do_PUT(self):self.handle_request(True)
 def do_DELETE(self):self.handle_request(True)
 def do_PATCH(self):self.handle_request(True)
 def handle_request(self,post):
  body=self.rfile.read(int(self.headers.get('Content-Length','0'))) if post else b''
  with (E/'http.jsonl').open('a') as f:f.write(json.dumps({'time_ns':time.time_ns(),'method':self.command,'path':self.path,'body':body.decode(errors='replace'),'cookie':self.headers.get('Cookie'),'headers':list(self.headers.items())})+'\n')
  status=200;headers={};out=b'gr-ok'
  p=self.path
  if p.startswith('http://'):
   # Proxy request form
   if '/proxy-auth' in p:
    if self.headers.get('Proxy-Authorization')=='Basic dXNlcjpwYXNz':
     out=('proxy-auth-ok:'+p).encode()
    else:
     status=407;headers['Proxy-Authenticate']='Basic realm="test"';out=b'need-proxy-auth'
   else:
    out=('proxied:'+p).encode()
  elif p=='/post':out=body
  elif p=='/put':out=b'put:'+body
  elif p=='/delete':out=b'delete:'+body
  elif p=='/patch':out=b'patch:'+body
  elif p=='/echo':out=self.command.encode()+b':'+body
  elif p=='/set-cookie':headers['Set-Cookie']='gr_cookie=roundtrip; Path=/'
  elif p=='/scope-set':headers['Set-Cookie']='scoped=1; Path=/scope'
  elif p=='/secure-set':headers['Set-Cookie']='secure_only=1; Path=/; Secure'
  elif p=='/delete-cookie':headers['Set-Cookie']='gr_cookie=gone; Path=/; Max-Age=0'
  elif p=='/cookie':out=self.headers.get('Cookie','').encode()
  elif p=='/zone-set':headers['Set-Cookie']='zc=zoneval; Path=/'
  elif p=='/zone-echo':out=self.headers.get('Cookie','').encode()
  elif p=='/cache-reset':
   with LOCK:
    CACHE_HITS['counter']=0;CACHE_HITS['etag']=0;CACHE_HITS['nocache']=0
   out=b'reset-ok'
  elif p=='/cache-hits':
   with LOCK:out=f"{CACHE_HITS['counter']},{CACHE_HITS['etag']},{CACHE_HITS['nocache']}".encode()
  elif p=='/cache-counter':
   with LOCK:CACHE_HITS['counter']+=1;n=CACHE_HITS['counter']
   headers['Cache-Control']='max-age=60';headers['ETag']='"v1"'
   out=f'hit={n}'.encode()
  elif p=='/cache-etag':
   with LOCK:CACHE_HITS['etag']+=1;n=CACHE_HITS['etag']
   if self.headers.get('If-None-Match')=='"et1"':
    status=304;out=b''
   else:
    headers['Cache-Control']='max-age=60';headers['ETag']='"et1"'
    out=f'etag-hit={n}'.encode()
  elif p=='/cache-nocache':
   with LOCK:CACHE_HITS['nocache']+=1;n=CACHE_HITS['nocache']
   headers['Cache-Control']='max-age=60'
   out=f'nc={n}'.encode()
  elif p=='/proxy-auth':out=b'direct-no-proxy'
  elif p=='/large-stream':out=b'S'*32768
  elif p.startswith('/scope/'):out=b'scoped=yes' if 'scoped=' in self.headers.get('Cookie','') else b'scoped=no'
  elif p=='/other':out=b'scoped=yes' if 'scoped=' in self.headers.get('Cookie','') else b'scoped=no'
  elif p=='/404':status=404;out=b'missing'
  elif p=='/redirect':status=302;headers['Location']='/final'
  elif p=='/final':out=b'redirect-ok'
  elif p=='/gzip':out=gzip.compress(b'decoded-ok');headers['Content-Encoding']='gzip'
  elif p=='/slow':time.sleep(.3);out=b'x'*65536
  self.send_response(status)
  for k,v in headers.items():self.send_header(k,v)
  if status!=304:self.send_header('Content-Length',str(len(out)))
  self.end_headers()
  try:
   if status!=304:
    for i in range(0,len(out),4096):self.wfile.write(out[i:i+4096]);self.wfile.flush();time.sleep(.015 if p=='/slow' else 0)
  except (BrokenPipeError,ConnectionResetError):pass
http.server.ThreadingHTTPServer(('127.0.0.1',18449),Handler).serve_forever()
