import http.server, sys
class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def do_POST(self):
        n = int(self.headers.get('Content-Length', 0)); b = self.rfile.read(n)
        self.send_response(200); self.send_header('Content-Length', str(len(b))); self.send_header('X-Echo', self.headers.get('X-Test','')); self.end_headers(); self.wfile.write(b)
    def do_GET(self):
        b = b"hello from the host origin\n"
        if self.path == "/big":
            b = bytes(range(256)) * 4096
        self.send_response(200); self.send_header('Content-Length', str(len(b))); self.end_headers(); self.wfile.write(b)
    def log_message(self, *a): sys.stderr.write("echoserver: " + (a[0] % a[1:]) + "\n")
http.server.HTTPServer(('127.0.0.1', 8080), H).serve_forever()
