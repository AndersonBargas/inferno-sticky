#!/usr/bin/env python3
"""Build the app packages and the catalog wm/virgil installs from.

    ./scripts/mkapps.py [-o out/apps] [--limbo out/host/limbo]

For each app of apps/catalog it compiles the listed Limbo sources, packs
them as dis/<path> in a ustar archive (app-<name>.tar, fixed owner, mode
and time, so the same source gives the same bytes) and writes apps.txt,
one tab-separated line per app:

    name version size sha256 file run title description

The release workflow publishes apps.txt and the tars with the release,
so https://github.com/<repo>/releases/latest/download/apps.txt is the
catalog Virgil reads (module/sysupdate.m, docs/apps.md).
"""
import argparse, hashlib, io, os, subprocess, sys, tarfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
APPL = os.path.join(ROOT, 'inferno-os', 'appl')
MOD = os.path.join(ROOT, 'inferno-os', 'module')


def parse(path):
    apps, cur = [], None
    for n, line in enumerate(open(path, encoding='utf-8'), 1):
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        k, _, v = line.partition(' ')
        if k == 'app':
            f = v.split(None, 2)
            if len(f) != 3:
                sys.exit('%s:%d: app <name> <version> <run>' % (path, n))
            cur = {'name': f[0], 'version': f[1], 'run': f[2], 'title': f[0], 'desc': '', 'dis': []}
            apps.append(cur)
        elif cur is None:
            sys.exit('%s:%d: %s before any app' % (path, n, k))
        elif k in ('title', 'desc'):
            if '\t' in v:
                sys.exit('%s:%d: no tabs' % (path, n))
            cur[k] = v
        elif k == 'dis':
            f = v.split()
            if len(f) != 2:
                sys.exit('%s:%d: dis <source> <path>' % (path, n))
            cur['dis'].append(tuple(f))
        else:
            sys.exit('%s:%d: unknown %s' % (path, n, k))
    return apps


def limbo(lim, src, out):
    d = os.path.dirname(os.path.join(APPL, src))
    env = dict(os.environ, ROOT=os.path.join(ROOT, 'inferno-os'))
    subprocess.run([lim, '-w', '-I' + MOD, '-I.', '-o', out, os.path.basename(src)],
                   cwd=d, env=env, check=True)


def addfile(tar, name, data, mode=0o644, isdir=False):
    ti = tarfile.TarInfo(name)
    ti.mtime = 0
    ti.uid = ti.gid = 0
    ti.uname = ti.gname = 'inferno'
    if isdir:
        ti.type = tarfile.DIRTYPE
        ti.mode = 0o755
        tar.addfile(ti)
    else:
        ti.size = len(data)
        ti.mode = mode
        tar.addfile(ti, io.BytesIO(data))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('-o', '--out', default=os.path.join(ROOT, 'out', 'apps'))
    ap.add_argument('--limbo', default=os.environ.get('LIMBO', os.path.join(ROOT, 'out', 'host', 'limbo')))
    ap.add_argument('--build', default=os.path.join(ROOT, 'out', 'apps-build'),
                    help='where the .dis files are compiled (not published)')
    ap.add_argument('--catalog', default=os.path.join(ROOT, 'apps', 'catalog'))
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    lines = ['# InfernoOS apps for the Sticky: name version size sha256 file run title description']
    for app in parse(a.catalog):
        files = []
        for src, dst in app['dis']:
            out = os.path.join(a.build, app['name'], dst)
            os.makedirs(os.path.dirname(out), exist_ok=True)
            limbo(a.limbo, src, out)
            files.append(('dis/' + dst, open(out, 'rb').read()))
        buf = io.BytesIO()
        with tarfile.open(fileobj=buf, mode='w', format=tarfile.USTAR_FORMAT) as tar:
            dirs = set()
            for name, _ in files:
                p = os.path.dirname(name)
                while p and p not in dirs:
                    dirs.add(p)
                    p = os.path.dirname(p)
            for d in sorted(dirs):
                addfile(tar, d, None, isdir=True)
            for name, data in sorted(files):
                addfile(tar, name, data)
        data = buf.getvalue()
        fn = 'app-%s.tar' % app['name']
        open(os.path.join(a.out, fn), 'wb').write(data)
        lines.append('\t'.join([app['name'], app['version'], str(len(data)),
                                hashlib.sha256(data).hexdigest(), fn, app['run'],
                                app['title'], app['desc']]))
        print('mkapps: %s %d bytes' % (fn, len(data)))
    open(os.path.join(a.out, 'apps.txt'), 'w').write('\n'.join(lines) + '\n')
    print('mkapps: %s' % os.path.join(a.out, 'apps.txt'))


if __name__ == '__main__':
    main()
