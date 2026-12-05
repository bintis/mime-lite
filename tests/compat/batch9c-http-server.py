import http.server,threading,time,json,gzip,sys
from pathlib import Path
E=Path(sys.argv[1]).resolve();E.mkdir(parents=True,exist_ok=True)
class Handler(http.server.BaseHTTPRequestHandler):
 def log_message(self,*a):pass
 def do_POST(self):self.handle_request(True)
 def do_GET(self):self.handle_request(False)
 def handle_request(self,post):
  body=self.rfile.read(int(self.headers.get('Content-Length','0'))) if post else b''
  with (E/'http.jsonl').open('a') as f:f.write(json.dumps({'time_ns':time.time_ns(),'method':self.command,'path':self.path,'body':body.decode(errors='replace'),'cookie':self.headers.get('Cookie'),'headers':list(self.headers.items())})+'\n')
  status=200;headers={};out=b'gr-ok'
  if self.path=='/post':out=body
  elif self.path=='/set-cookie':headers['Set-Cookie']='gr_cookie=roundtrip; Path=/'
  elif self.path=='/cookie':out=self.headers.get('Cookie','').encode()
  elif self.path=='/404':status=404;out=b'missing'
  elif self.path=='/redirect':status=302;headers['Location']='/final'
  elif self.path=='/final':out=b'redirect-ok'
  elif self.path=='/gzip':out=gzip.compress(b'decoded-ok');headers['Content-Encoding']='gzip'
  elif self.path=='/slow':time.sleep(.3);out=b'x'*65536
  self.send_response(status)
  for k,v in headers.items():self.send_header(k,v)
  self.send_header('Content-Length',str(len(out)));self.end_headers()
  try:
   for i in range(0,len(out),4096):self.wfile.write(out[i:i+4096]);self.wfile.flush();time.sleep(.015 if self.path=='/slow' else 0)
  except (BrokenPipeError,ConnectionResetError):pass
http.server.ThreadingHTTPServer(('127.0.0.1',18449),Handler).serve_forever()
