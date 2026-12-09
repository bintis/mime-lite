import sys
import http.server, ssl, threading, time, pathlib, json
E=pathlib.Path(sys.argv[1]).resolve()
class H(http.server.BaseHTTPRequestHandler):
 protocol_version='HTTP/1.1'
 def do_GET(self):
  cert=self.connection.getpeercert();name=next((v for r in cert.get('subject',()) for k,v in r if k=='commonName'),'none') if cert else 'none'
  body=name.encode();self.send_response(200);self.send_header('Content-Length',str(len(body)));self.end_headers();self.wfile.write(body);self.wfile.flush()
  with (E/'connections.jsonl').open('a') as f:f.write(json.dumps(dict(port=self.server.server_port,version=self.connection.version(),reused=self.connection.session_reused,identity=name,peer=self.client_address))+'\n')
 def log_message(self,*a):pass
for port,version in [(18543,ssl.TLSVersion.TLSv1_2),(18544,ssl.TLSVersion.TLSv1_3)]:
 server=http.server.ThreadingHTTPServer(('127.0.0.1',port),H);ctx=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER);ctx.minimum_version=ctx.maximum_version=version;ctx.load_cert_chain(E/'localhost.pem',E/'localhost.key');ctx.load_verify_locations(E/'ca.pem');ctx.verify_mode=ssl.CERT_OPTIONAL;server.socket=ctx.wrap_socket(server.socket,server_side=True);threading.Thread(target=server.serve_forever,daemon=True).start()
print('client certificate test servers ready',flush=True)
while True:time.sleep(1)
