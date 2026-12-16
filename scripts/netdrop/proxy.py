# TCP proxy whose link can be cut: mode "up", "black" (keep sockets, forward nothing),
# "down" (reset every connection and refuse new ones).
import socket, threading, select, time
class Proxy:
    def __init__(self, lport, dport):
        self.mode = "up"; self.dport = dport; self.conns = []; self.lock = threading.Lock()
        self.ls = socket.socket(); self.ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.ls.bind(("0.0.0.0", lport)); self.ls.listen(16)
        threading.Thread(target=self.accept, daemon=True).start()
    def accept(self):
        while True:
            c, _ = self.ls.accept()
            if self.mode == "down":
                c.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, b'\1\0\0\0\0\0\0\0'); c.close(); continue
            try:
                d = socket.create_connection(("127.0.0.1", self.dport))
            except OSError:
                c.close(); continue
            with self.lock: self.conns.append((c, d))
            threading.Thread(target=self.pump, args=(c, d), daemon=True).start()
    def pump(self, a, b):
        try:
            while True:
                r, _, _ = select.select([a, b], [], [], 0.2)
                if self.mode == "down": break
                if self.mode == "black": continue
                for s in r:
                    data = s.recv(65536)
                    if not data: raise OSError
                    (b if s is a else a).sendall(data)
        except OSError: pass
        for s in (a, b):
            try: s.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, b'\1\0\0\0\0\0\0\0'); s.close()
            except OSError: pass
        with self.lock:
            if (a, b) in self.conns: self.conns.remove((a, b))
    def set(self, m): self.mode = m
