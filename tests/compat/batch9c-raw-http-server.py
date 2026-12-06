import http.server, threading


class Echo(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def do_GET(self):
        raw = f"{self.command} {self.path} {self.request_version}\r\n"
        raw += "".join(f"{key}: {value}\r\n" for key, value in self.headers.items())
        raw += "\r\n"
        body = raw.encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)
        self.close_connection = True


for port in (18450, 18451):
    server = http.server.ThreadingHTTPServer(("127.0.0.1", port), Echo)
    threading.Thread(target=server.serve_forever, daemon=True).start()

print("raw http servers ready", flush=True)
threading.Event().wait()
