#!/usr/bin/env python3
"""Build the app packages and the catalog wm/virgil installs from.

    ./scripts/mkapps.py [-o out/apps] [--limbo out/host/limbo]

For each app in apps/<name>/app it compiles the listed Limbo sources, packs
them as dis/<path> in a ustar archive (app-<name>.tar, fixed owner, mode
and time, so the same source gives the same bytes) and writes apps.txt,
one tab-separated line per app:

    name version size sha256 file run title description

The apps workflow (.github/workflows/apps.yml) publishes apps.txt and
the tars in the release tagged "apps", apart from the system releases, so
https://github.com/<repo>/releases/download/apps/apps.txt is the catalog
Virgil reads (module/sysupdate.m, apps/README.md).
"""
import argparse, hashlib, io, os, re, subprocess, sys, tarfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
APPL = os.path.join(ROOT, 'inferno-os', 'appl')
MOD = os.path.join(ROOT, 'inferno-os', 'module')


def parse(appsdir, only=None):
    """apps/<name>/app: version, run, title, desc and "dis <source> <path>"
    lines; a service has a service.json beside it in place of run
    (module/services.m).  A source "appl/..." is under inferno-os/appl; any other is
    relative to the app's own folder."""
    apps = []
    for name in sorted(os.listdir(appsdir)):
        path = os.path.join(appsdir, name, 'app')
        if not os.path.isfile(path) or (only and name not in only):
            continue
        if not re.fullmatch(r'[a-z0-9_-]{1,32}', name):
            sys.exit('%s: the folder name is the app name: a-z 0-9 - _' % path)
        cur = {'name': name, 'version': None, 'run': None, 'title': name, 'desc': '', 'dis': [], 'data': [],
               'service': None}
        # a background service (module/services.m): service.json beside
        # `app' says what to run and what the user sets; opening the app
        # opens its page in Virgil
        sj = os.path.join(appsdir, name, 'service.json')
        if os.path.isfile(sj):
            cur['service'] = service(sj)
            cur['run'] = 'wm/virgil svc ' + name
        for n, line in enumerate(open(path, encoding='utf-8'), 1):
            line = line.strip()
            if not line or line.startswith('#'):
                continue
            k, _, v = line.partition(' ')
            v = v.strip()
            if '\t' in v:
                sys.exit('%s:%d: no tabs' % (path, n))
            if k in ('version', 'run', 'title', 'desc'):
                cur[k] = v
            elif k == 'dis':
                f = v.split()
                if len(f) != 2:
                    sys.exit('%s:%d: dis <source> <path under dis/>' % (path, n))
                src = f[0]
                if src.startswith('appl/'):
                    src = os.path.join(APPL, src[5:])
                else:
                    src = os.path.join(appsdir, name, src)
                cur['dis'].append((src, f[1]))
            elif k == 'file':
                f = v.split()
                if len(f) != 2:
                    sys.exit('%s:%d: file <source in the app folder> <path in the package>' % (path, n))
                cur['data'].append(('file', os.path.join(appsdir, name, f[0]), None, f[1]))
            elif k == 'fetch':
                f = v.split()
                if len(f) != 3 or not f[0].startswith('https://') or not re.fullmatch(r'[0-9a-f]{64}', f[1]):
                    sys.exit('%s:%d: fetch <https URL> <sha256> <path in the package>' % (path, n))
                cur['data'].append(('fetch', f[0], f[1], f[2]))
            else:
                sys.exit('%s:%d: unknown %s' % (path, n, k))
        if not cur['version'] or not cur['run'] or not cur['dis']:
            sys.exit('%s: needs version, run (or a service.json) and at least one dis line' % path)
        apps.append(cur)
    return apps


def service(path):
    """service.json, checked: the Sticky reads it as it is."""
    import json
    raw = open(path, 'rb').read()
    try:
        j = json.loads(raw)
    except ValueError as e:
        sys.exit('%s: %s' % (path, e))
    if not isinstance(j, dict) or not isinstance(j.get('run'), str) or not j['run'].strip():
        sys.exit('%s: needs "run": the command' % path)
    if j.get('start', 'manual') not in ('manual', 'auto'):
        sys.exit('%s: "start" is "manual" or "auto"' % path)
    if j.get('after', 'net') != 'net':
        sys.exit('%s: "after" is "net"' % path)
    if j.get('restart', 'failure') != 'failure':
        sys.exit('%s: "restart" is "failure"' % path)
    keys = set()
    for f in j.get('fields', []):
        if not isinstance(f, dict) or not isinstance(f.get('name'), str):
            sys.exit('%s: every field needs a "name"' % path)
        key = re.sub(r'[^a-z0-9_-]', '', f['name'].lower().replace(' ', '_'))[:32]
        if not key or key in ('start', 'service') or key in keys:
            sys.exit('%s: field %r: its key (%r) is empty, reserved or used twice' % (path, f['name'], key))
        keys.add(key)
        if f.get('type', 'string') != 'string':
            sys.exit('%s: field %r: "type" is "string"' % (path, f['name']))
        if 'regex' in f:
            try:
                re.compile(f['regex'])
            except re.error as e:
                sys.exit('%s: field %r: regex: %s' % (path, f['name'], e))
    for v in re.findall(r'\$([A-Za-z0-9_-]+)', j['run']):
        if v not in keys:
            sys.exit('%s: run uses $%s, which is not a field' % (path, v))
    return raw


def limbo(lim, src, out):
    d = os.path.dirname(src)
    env = dict(os.environ, ROOT=os.path.join(ROOT, 'inferno-os'))
    subprocess.run([lim, '-w', '-I' + MOD, '-I.', '-o', out, os.path.basename(src)],
                   cwd=d, env=env, check=True)


def fetch(url, sha, cache):
    """A data file from a fixed URL (an upstream release asset), checked
    against its SHA-256 and kept in the build cache."""
    os.makedirs(cache, exist_ok=True)
    path = os.path.join(cache, sha)
    if os.path.exists(path) and hashlib.sha256(open(path, 'rb').read()).hexdigest() == sha:
        return open(path, 'rb').read()
    import urllib.request
    with urllib.request.urlopen(url, timeout=120) as r:
        data = r.read()
    got = hashlib.sha256(data).hexdigest()
    if got != sha:
        sys.exit('mkapps: %s: sha256 %s, expected %s' % (url, got, sha))
    open(path, 'wb').write(data)
    return data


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
    ap.add_argument('--apps', default=os.path.join(ROOT, 'apps'))
    ap.add_argument('names', nargs='*', help='only these apps')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    lines = ['# InfernoOS apps for the Sticky: name version size sha256 file run title description']
    for app in parse(a.apps, a.names):
        files = []
        for src, dst in app['dis']:
            out = os.path.join(a.build, app['name'], dst)
            os.makedirs(os.path.dirname(out), exist_ok=True)
            limbo(a.limbo, src, out)
            files.append(('dis/' + dst, open(out, 'rb').read()))
        for kind, src, sha, dst in app['data']:
            if dst.startswith('/') or '..' in dst.split('/') or dst in ('app', 'service.json') or dst.startswith('dis/'):
                sys.exit('mkapps: %s: bad package path %s' % (app['name'], dst))
            if kind == 'file':
                data = open(src, 'rb').read()
            else:
                data = fetch(src, sha, os.path.join(a.build, 'cache'))
            files.append((dst, data))
        if app['service']:
            files.append(('service.json', app['service']))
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
