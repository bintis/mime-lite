import sys
import http.server,ssl,threading,time,pathlib,json
E=pathlib.Path(sys.argv[1]).resolve()
class H(http.server.BaseHTTPRequestHandler):
 def do_GET(self):
  if self.path=='/slow':time.sleep(2)
  b=b'batch9-tls-ok';self.send_response(200);self.send_header('Content-Length',str(len(b)));self.end_headers();self.wfile.write(b)
  with (E/'connections.jsonl').open('a') as f:f.write(json.dumps({'port':self.server.server_port,'version':self.connection.version() if hasattr(self.connection,'version') else 'HTTP','reused':self.connection.session_reused if hasattr(self.connection,'session_reused') else False})+'\n')
 def log_message(self,*a):pass
for port,v in [(18443,ssl.TLSVersion.TLSv1_2),(18444,ssl.TLSVersion.TLSv1_3)]:
 server=http.server.ThreadingHTTPServer(('127.0.0.1',port),H);ctx=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER);ctx.minimum_version=ctx.maximum_version=v;ctx.load_cert_chain(E/'server.pem',E/'server.key');server.socket=ctx.wrap_socket(server.socket,server_side=True);threading.Thread(target=server.serve_forever,daemon=True).start()
server=http.server.ThreadingHTTPServer(('127.0.0.1',18445),H);threading.Thread(target=server.serve_forever,daemon=True).start()
print('servers ready',flush=True)
while True:time.sleep(1)
