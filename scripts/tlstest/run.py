#!/usr/bin/env python3
"""The TLS client (lib/cftls) against openssl s_server, in QEMU.

    scripts/tlstest/build.sh                    # out/tlstest/flash.bin
    python3 scripts/tlstest/run.py              # the local servers
    python3 scripts/tlstest/run.py www.uol.com.br pypi.org    # and these

Each server takes one cipher suite or one group only, and the guest fetches
100 KB from it with tlsbench.  Before them vmfree.b checks that the
elliptic curves let the other programs run.  A forwarder in between reads the ServerHello,
which is in the clear, and tells what the server chose.  Real servers are
reached through $HTTPS_PROXY if it is set.  The log goes to
out/smoke/tlstest.log; the exit status is 1 if a case failed.
"""
import os
import re
import shutil
import socket
import subprocess
import sys
import threading
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "netdrop"))
from drive import Guest, ROOT

OUT = os.path.join(ROOT, "out/tlstest")
PKI = os.path.join(OUT, "pki")
LOG = os.environ.get("LOG", os.path.join(ROOT, "out/smoke/tlstest.log"))
HRR = bytes.fromhex("cf21ad74e59a6111be1d8c021e65b891c2a211167abb8c5e079e09e2c8a8339c")
SUITES = {0x1301: "AES-GCM", 0x1303: "ChaCha20"}
GROUPS = {0x1d: "X25519", 0x17: "P-256"}
failed = 0


def check(what, ok, got=""):
    global failed
    print("tlstest: %s %s%s" % ("ok  " if ok else "FAIL", what, "" if ok else ": " + repr(got)), flush=True)
    if not ok:
        failed += 1


def hellos(b):
    """what the ServerHellos at the start of a server's bytes say"""
    r = []
    while len(b) >= 5 and b[0] in (20, 22):
        n = int.from_bytes(b[3:5], "big")
        m, t, b = b[5:5+n], b[0], b[5+n:]
        if t != 22 or len(m) < 40 or m[0] != 2:
            continue
        o = 4 + 2 + 32
        o += 1 + m[o]
        suite = int.from_bytes(m[o:o+2], "big")
        o += 5
        group = None
        while o + 4 <= len(m):
            x, l = int.from_bytes(m[o:o+2], "big"), int.from_bytes(m[o+2:o+4], "big")
            if x == 51:
                group = int.from_bytes(m[o+4:o+6], "big")
            o += 4 + l
        name = "retry " if m[6:38] == HRR else ""
        r.append(name + "%s %s" % (SUITES.get(suite, hex(suite)), GROUPS.get(group, group)))
    return r


def versions(b):
    """the record version of each handshake record a client sent in the clear"""
    r = []
    while len(b) >= 5 and b[0] in (20, 22):
        if b[0] == 22:
            r.append(b[1:3].hex())
        b = b[5+int.from_bytes(b[3:5], "big"):]
    return r


class Forwarder:
    """a port of the host for the guest; .seen: the ServerHellos of the last
    connection, .sent: the versions of the ClientHellos' records"""
    def __init__(self, dial):
        self.dial = dial
        self.seen = []
        self.sent = []
        self.s = socket.create_server(("127.0.0.1", 0))
        self.port = self.s.getsockname()[1]
        threading.Thread(target=self.run, daemon=True).start()

    def run(self):
        while True:
            c, _ = self.s.accept()
            threading.Thread(target=self.serve, args=(c,), daemon=True).start()

    def serve(self, c):
        try:
            u = self.dial()
        except OSError as e:
            print("tlstest: forwarder: %s" % e, flush=True)
            c.close()
            return
        threading.Thread(target=self.copy, args=(c, u, bytearray(), True), daemon=True).start()
        self.copy(u, c, bytearray())

    def copy(self, a, b, head, client=False):
        try:
            while True:
                d = a.recv(65536)
                if not d:
                    break
                if len(head) < 4096:
                    head += d
                    if client:
                        self.sent = versions(bytes(head))
                    else:
                        self.seen = hellos(bytes(head))
                b.sendall(d)
        except OSError:
            pass
        try:
            b.shutdown(socket.SHUT_WR)
        except OSError:
            pass


def real(host):
    proxy = os.environ.get("HTTPS_PROXY", "")
    if not proxy:
        return socket.create_connection((host, 443), 20)
    h, p = re.sub(r"^https?://", "", proxy).rstrip("/").rsplit(":", 1)
    s = socket.create_connection((h, int(p)), 20)
    s.sendall(("CONNECT %s:443 HTTP/1.1\r\nHost: %s:443\r\n\r\n" % (host, host)).encode())
    b = b""
    while b"\r\n\r\n" not in b:
        d = s.recv(1)
        if not d:
            raise OSError("proxy closed")
        b += d
    if b.split()[1] != b"200":
        raise OSError("proxy: " + b.splitlines()[0].decode())
    s.settimeout(None)
    return s


def server(key, *args):
    """an openssl s_server that serves the files of PKI"""
    with socket.create_server(("127.0.0.1", 0)) as s:
        port = s.getsockname()[1]
    p = subprocess.Popen(["openssl", "s_server", "-accept", "127.0.0.1:%d" % port, "-tls1_3",
        "-cert", key + ".pem", "-key", key + ".key", *args],
        cwd=PKI, stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _ in range(50):
        try:
            socket.create_connection(("127.0.0.1", port), 1).close()
            break
        except OSError:
            time.sleep(0.1)
    return p, port


CASES = [
    # name, key, s_server arguments, what it must choose (None: an error, and its text)
    ("a server with everything", "ec", [], ["ChaCha20 X25519"]),
    ("AES-GCM only", "ec", ["-ciphersuites", "TLS_AES_128_GCM_SHA256"], ["AES-GCM X25519"]),
    ("ChaCha20 only, RSA", "rsa", ["-ciphersuites", "TLS_CHACHA20_POLY1305_SHA256"], ["ChaCha20 X25519"]),
    ("P-256 only", "ec", ["-groups", "P-256"], ["retry ChaCha20 P-256", "ChaCha20 P-256"]),
    ("P-256 and AES-GCM only, RSA", "rsa", ["-groups", "P-256", "-ciphersuites", "TLS_AES_128_GCM_SHA256"],
        ["retry AES-GCM P-256", "AES-GCM P-256"]),
    ("P-384 only", "ec", ["-groups", "P-384"], "alert 40"),
    ("its own certificate twice, then the chain", "deep", ["-cert_chain", "twice.chain"], ["ChaCha20 X25519"]),
    ("the chain out of order", "deep", ["-cert_chain", "mixed.chain"], ["ChaCha20 X25519"]),
    ("an intermediate missing", "deep", ["-cert_chain", "short.chain"], "does not end at a trusted root"),
    ("an intermediate with another key", "deep", ["-cert_chain", "forged.chain"], "broken certificate chain"),
    ("signed by a certificate that is no CA", "under", ["-cert_chain", "notca.chain"], "is not a CA"),
    ("two CAs that sign each other", "loop", ["-cert_chain", "loop.chain"], "does not end at a trusted root"),
    ("AES-256 only", "ec", ["-ciphersuites", "TLS_AES_256_GCM_SHA384"], "alert 40"),
]


def vmfree(g, arg, what):
    out = g.cmd("/lib/cftunnel/vmfree " + arg, tmo=240)
    print("\n".join(l for l in out.splitlines() if l.startswith("vmfree: ")), flush=True)
    check(what, "vmfree: passed" in out, out[-500:])


def pauses():
    """how long the curves stop the other programs, in instructions"""
    img = os.path.join(OUT, "pauses.bin")
    shutil.copyfile(os.path.join(OUT, "flash.bin"), img)
    os.environ["ICOUNT"] = "2"
    try:
        g = Guest(img, [], LOG + ".pauses")
    finally:
        del os.environ["ICOUNT"]
    try:
        g.wait(r"\n; ", 180)	# slow to boot, counting instructions
        vmfree(g, "-p", "other programs run during the curves")
    finally:
        g.kill()
        os.unlink(img)


def main():
    os.makedirs(os.path.dirname(LOG), exist_ok=True)
    pauses()
    img = os.path.join(OUT, "run.bin")
    with open(os.path.join(OUT, "flash.bin"), "rb") as f, open(img, "wb") as t:
        t.write(f.read())
    g = Guest(img, [], LOG)
    try:
        g.wait(r"\n; ", 60)
        g.cmd("echo bind ether /net/ether0 > /net/ipifc/clone")
        g.cmd("ip/dhcp /net/ipifc/0", tmo=60)
        out = g.cmd("tlsbench -n 1 -a tcp!10.0.2.2!1 x")
        check("the RFCs' test vectors", "test vectors ok" in out, out)
        if failed:
            sys.exit(1)
        vmfree(g, "", "the curves with the VM released")
        for name, key, args, want in CASES:
            p, port = server(key, "-WWW", *args)
            fw = Forwarder(lambda: socket.create_connection(("127.0.0.1", port)))
            out = g.cmd("tlsbench -n 1 -C /lib/cftunnel/test-ca.pem -a tcp!10.0.2.2!%d t.test /body" % fw.port, tmo=90)
            p.kill()
            if isinstance(want, str):
                check(name + ": refused", want in out, out)
                continue
            check("%s: %s" % (name, ", ".join(want)), fw.seen == want, (fw.seen, out))
            if len(want) == 2:
                check(name + ": record versions", fw.sent == ["0301", "0303"], fw.sent)
            m = re.search(r", (\d+) bytes in", out)
            check(name + ": 100 KB arrive", m is not None and int(m.group(1)) > 100000, out)
        keyupdate(g)
        cookies(g)
        for host in sys.argv[1:]:
            fw = Forwarder(lambda: real(host))
            out = g.cmd("tlsbench -n 1 -a tcp!10.0.2.2!%d %s /" % (fw.port, host), tmo=90)
            check("%s: %s" % (host, ", ".join(fw.seen)), "HTTP/1.1 " in out, (fw.seen, out))
            print("\n".join(l for l in out.splitlines() if l.startswith(host)), flush=True)
    finally:
        g.kill()
        os.unlink(img)
    sys.exit(1 if failed else 0)


def typed(g, args, lines):
    """what the guest gets from a server that sends these lines, a second apart"""
    p, port = server("ec", *args)
    fw = Forwarder(lambda: socket.create_connection(("127.0.0.1", port)))

    def feed():
        for _ in range(300):
            if fw.seen and "retry" not in fw.seen[-1]:
                break
            time.sleep(0.1)
        time.sleep(4)
        for l in lines + ["Q"]:
            p.stdin.write((l + "\n").encode())
            p.stdin.flush()
            time.sleep(1)
    t = threading.Thread(target=feed, daemon=True)
    t.start()
    out = g.cmd("tlsbench -n 1 -C /lib/cftunnel/test-ca.pem -a tcp!10.0.2.2!%d t.test /" % fw.port, tmo=90)
    t.join()
    p.kill()
    return fw.seen, out


def keyupdate(g):
    """s_server's K: new keys both ways, in the middle of the answer"""
    for suite in ("TLS_CHACHA20_POLY1305_SHA256", "TLS_AES_128_GCM_SHA256"):
        # 17 bytes of the first line, 4 and 6 after a KeyUpdate each
        seen, out = typed(g, ["-ciphersuites", suite], ["HTTP/1.1 200 one", "K", "two", "K", "three"])
        check("key update, " + suite, ", 27 bytes in" in out, (seen, out))


def cookies(g):
    """-stateless: a HelloRetryRequest with a cookie, which must come back"""
    for args, want in (
            ([], ["retry ChaCha20 None", "ChaCha20 X25519"]),
            (["-groups", "P-256"], ["retry ChaCha20 P-256", "ChaCha20 P-256"])):
        seen, out = typed(g, ["-stateless"] + args, ["HTTP/1.1 200 one"])
        check("a cookie: " + ", ".join(want), seen == want and ", 17 bytes in" in out, (seen, out))


main()
