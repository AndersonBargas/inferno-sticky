#!/usr/bin/env python3
"""Servidor 9P2000 minimo, somente leitura, de um diretorio do host.

    ./scripts/serve9p.py out/ota            # escuta em 0.0.0.0:5640
    ./scripts/serve9p.py -p 5640 out/ota

Serve para a atualizacao pelo ar (docs/ota.md): o Sticky monta o
diretorio sem autenticacao e copia o kernel e o root FS para o outro slot:

    ; mkdir /tmp/h
    ; mount -A tcp!10.0.2.2!5640 /tmp/h       # 10.0.2.2 = o host no QEMU
    ; cat /tmp/h/kernel.bin >/dev/otakernel
    ; cat /tmp/h/rootfs.img >/dev/otarootfs
    ; echo commit >/dev/otactl

So' leitura (Twrite/Tcreate/Tremove/Twstat respondem erro), sem
autenticacao (Tauth responde erro, que e' o que `mount -A' espera) e sem
seguir links para fora do diretorio servido.  Um cliente por vez em cada
conexao; varias conexoes ao mesmo tempo (uma thread por conexao).  Use so'
numa rede de confianca: nada aqui e' cifrado nem autenticado.
"""

import argparse
import os
import socket
import stat as st
import struct
import sys
import threading

Tversion, Rversion = 100, 101
Tauth = 102
Tattach, Rattach = 104, 105
Rerror = 107
Tflush, Rflush = 108, 109
Twalk, Rwalk = 110, 111
Topen, Ropen = 112, 113
Tread, Rread = 116, 117
Tclunk, Rclunk = 120, 121
Tremove, Rremove = 122, 123
Tstat, Rstat = 124, 125

QTDIR = 0x80
DMDIR = 0x80000000
NOFID = 0xffffffff


def pstr(s):
    b = s.encode()
    return struct.pack('<H', len(b)) + b


def gstr(b, o):
    n = struct.unpack_from('<H', b, o)[0]
    return b[o + 2:o + 2 + n].decode(errors='replace'), o + 2 + n


class Conn:
    def __init__(self, sock, root, verbose):
        self.s = sock
        self.root = os.path.realpath(root)
        self.fids = {}
        self.msize = 8192
        self.verbose = verbose
        self.paths = {}

    def qid(self, path):
        sb = os.stat(path)
        t = QTDIR if st.S_ISDIR(sb.st_mode) else 0
        return struct.pack('<BIQ', t, int(sb.st_mtime) & 0xffffffff, sb.st_ino)

    def statbuf(self, path):
        sb = os.stat(path)
        name = '/' if path == self.root else os.path.basename(path)
        mode = sb.st_mode & 0o555
        length = sb.st_size
        if st.S_ISDIR(sb.st_mode):
            mode |= DMDIR
            length = 0
        body = struct.pack('<HI', 0, 0) + self.qid(path) + struct.pack(
            '<IIIQ', mode, int(sb.st_atime), int(sb.st_mtime), length)
        body += pstr(name) + pstr('ota') + pstr('ota') + pstr('')
        return struct.pack('<H', len(body)) + body

    def inside(self, path):
        p = os.path.realpath(path)
        return p == self.root or p.startswith(self.root + os.sep)

    def recv(self, n):
        b = b''
        while len(b) < n:
            c = self.s.recv(n - len(b))
            if not c:
                raise EOFError
            b += c
        return b

    def reply(self, typ, tag, body=b''):
        self.s.sendall(struct.pack('<IBH', 7 + len(body), typ, tag) + body)

    def error(self, tag, msg):
        self.reply(Rerror, tag, pstr(msg))

    def serve(self):
        while True:
            size = struct.unpack('<I', self.recv(4))[0]
            m = self.recv(size - 4)
            typ, tag = struct.unpack_from('<BH', m, 0)
            try:
                self.handle(typ, tag, m, 3)
            except (OSError, KeyError, ValueError) as e:
                self.error(tag, str(e) or 'erro')

    def handle(self, typ, tag, m, o):
        if typ == Tversion:
            msize = struct.unpack_from('<I', m, o)[0]
            ver, _ = gstr(m, o + 4)
            self.msize = min(msize, 65536)
            self.fids.clear()
            v = '9P2000' if ver.startswith('9P2000') else 'unknown'
            self.reply(Rversion, tag, struct.pack('<I', self.msize) + pstr(v))
        elif typ == Tauth:
            self.error(tag, 'sem autenticacao: use mount -A')
        elif typ == Tattach:
            fid = struct.unpack_from('<I', m, o)[0]
            self.fids[fid] = {'path': self.root, 'open': None}
            self.reply(Rattach, tag, self.qid(self.root))
        elif typ == Tflush:
            self.reply(Rflush, tag)
        elif typ == Twalk:
            fid, newfid, n = struct.unpack_from('<IIH', m, o)
            o += 10
            path = self.fids[fid]['path']
            qids = []
            for i in range(n):
                name, o = gstr(m, o)
                if name == '..':
                    np = os.path.dirname(path) if path != self.root else path
                elif '/' in name or name in ('', '.'):
                    break
                else:
                    np = os.path.join(path, name)
                if not os.path.exists(np) or not self.inside(np):
                    break
                path = np
                qids.append(self.qid(path))
            if n > 0 and not qids:
                self.error(tag, 'arquivo nao existe')
                return
            if len(qids) == n:
                self.fids[newfid] = {'path': path, 'open': None}
            self.reply(Rwalk, tag, struct.pack('<H', len(qids)) + b''.join(qids))
        elif typ == Topen:
            fid, mode = struct.unpack_from('<IB', m, o)
            if mode & 3 not in (0, 3) or mode & 0x10:
                self.error(tag, 'somente leitura')
                return
            f = self.fids[fid]
            if os.path.isdir(f['path']):
                ents = sorted(os.listdir(f['path']))
                f['dir'] = b''.join(self.statbuf(os.path.join(f['path'], e))
                                    for e in ents
                                    if self.inside(os.path.join(f['path'], e)))
                f['open'] = 'dir'
            else:
                f['open'] = open(f['path'], 'rb')
            self.reply(Ropen, tag, self.qid(f['path']) + struct.pack('<I', self.msize - 24))
        elif typ == Tread:
            fid, off, count = struct.unpack_from('<IQI', m, o)
            f = self.fids[fid]
            count = min(count, self.msize - 11)
            if f['open'] == 'dir':
                d = f['dir']
                # whole stat entries only, starting at off
                end = off
                while end < len(d):
                    n = struct.unpack_from('<H', d, end)[0] + 2
                    if end + n - off > count:
                        break
                    end += n
                data = d[off:end]
            elif f['open'] is None:
                self.error(tag, 'arquivo nao aberto')
                return
            else:
                f['open'].seek(off)
                data = f['open'].read(count)
            if self.verbose and data and f['open'] != 'dir' and off % (256 * 1024) < count:
                print('serve9p: %s %d KB' % (os.path.basename(f['path']), off // 1024),
                      file=sys.stderr)
            self.reply(Rread, tag, struct.pack('<I', len(data)) + data)
        elif typ in (Tclunk, Tremove):
            fid = struct.unpack_from('<I', m, o)[0]
            f = self.fids.pop(fid, None)
            if f and f['open'] not in (None, 'dir'):
                f['open'].close()
            if typ == Tremove:
                self.error(tag, 'somente leitura')
            else:
                self.reply(Rclunk, tag)
        elif typ == Tstat:
            fid = struct.unpack_from('<I', m, o)[0]
            sb = self.statbuf(self.fids[fid]['path'])
            self.reply(Rstat, tag, struct.pack('<H', len(sb)) + sb)
        else:
            self.error(tag, 'somente leitura')


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('dir')
    ap.add_argument('-p', '--port', type=int, default=5640)
    ap.add_argument('-a', '--addr', default='0.0.0.0')
    ap.add_argument('-v', '--verbose', action='store_true')
    a = ap.parse_args()
    if not os.path.isdir(a.dir):
        sys.exit('serve9p: %s nao e\' um diretorio' % a.dir)
    ls = socket.socket()
    ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ls.bind((a.addr, a.port))
    ls.listen(4)
    print('serve9p: %s em %s:%d (somente leitura, sem autenticacao)'
          % (os.path.realpath(a.dir), a.addr, a.port), file=sys.stderr)
    while True:
        s, peer = ls.accept()
        print('serve9p: conexao de %s:%d' % peer, file=sys.stderr)

        def run(s=s):
            try:
                Conn(s, a.dir, a.verbose).serve()
            except (EOFError, ConnectionError):
                pass
            finally:
                s.close()
        threading.Thread(target=run, daemon=True).start()


if __name__ == '__main__':
    main()
