#!/usr/bin/env python3
"""Cut a board's flash image into the files of a GitHub release.

    ./scripts/mkrelease.py [--board reterminal-sticky] [--tag v0.1.0] [--out out/release]

Input: out/<board>/{flash.bin,kernel.bin,rootfs.img}, from build-all.sh
(mkflash.sh assembles flash.bin), and the board's partitions.csv.

Output, in --out:

    boot.bin                  flash.bin[0x0 : ota_0]: bootloader (size field
                              already rewritten by merge_bin), partition table,
                              and nvs/otadata/phy_init erased (0xFF)
    kernel.bin                the app, written at ota_0
    rootfs.img                the root FS, written at rootfs0
    inferno-sticky-flash.bin  the whole flash.bin, for esptool on the command line
    manifest.json             offsets, sizes and SHA-256 of all of the above
    SHA256SUMS

The names do not carry the version, so
https://github.com/<owner>/<repo>/releases/latest/download/manifest.json always
names the newest release; the version is inside the manifest.

The web flasher (andersonbargas.com/infernoos) puts the three parts on a
buffer of 0xFF and writes it from 0x0:

    install  the buffer is the whole flash (16 MB): the same bytes as
             flash.bin, so /data starts erased -- ./scripts/flash.sh
    update   the buffer stops where the `data' partition starts: the same
             bytes as KEEPDATA=1 ./scripts/flash.sh, so /data (WiFi, the
             tunnel token, the keys) is kept, otadata goes blank and the
             unit boots slot 0

This script assembles both buffers from the parts and checks them against
flash.bin before writing anything, so the flasher cannot drift from mkflash.
It refuses a kernel built with FAULTTEST=1, whose devices crash the system and
make the flash fail on purpose.
"""

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def partitions(csv):
    table = {}
    for line in open(csv):
        line = line.split('#')[0].strip()
        if not line:
            continue
        f = [x.strip() for x in line.split(',')]
        if len(f) >= 5 and f[3] and f[4]:
            table[f[0]] = (int(f[3], 0), int(f[4], 0))
    return table


# the devices of an image built with FAULTTEST=1 (devfault.c, health.c)
FAILPOINTS = (b'faultctl', b'healthtest')


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def git(*args):
    try:
        return subprocess.check_output(('git', '-C', ROOT) + args, text=True).strip()
    except (OSError, subprocess.CalledProcessError):
        return ''


def assemble(parts, length):
    buf = bytearray(b'\xff' * length)
    for p in parts:
        end = p['offset'] + len(p['data'])
        if end > length:
            sys.exit('mkrelease: %s ends at 0x%x, past 0x%x' % (p['name'], end, length))
        buf[p['offset']:end] = p['data']
    return bytes(buf)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--board', default='reterminal-sticky')
    ap.add_argument('--tag', default='')
    ap.add_argument('--flags', default=os.environ.get('IMAGE_FLAGS', ''),
                    help='make flags the image was built with (recorded only)')
    ap.add_argument('--out', default=os.path.join(ROOT, 'out', 'release'))
    a = ap.parse_args()

    bdir = os.path.join(ROOT, 'out', a.board)
    csv = os.path.join(ROOT, 'inferno-os', 'os', a.board, 'partitions.csv')
    if not os.path.exists(csv):
        csv = os.path.join(ROOT, 'partitions.csv')
    table = partitions(csv)
    for name in ('ota_0', 'rootfs0', 'data'):
        if name not in table:
            sys.exit('mkrelease: %s has no %s partition' % (csv, name))
    flash = open(os.path.join(bdir, 'flash.bin'), 'rb').read()
    kernel = open(os.path.join(bdir, 'kernel.bin'), 'rb').read()
    rootfs = open(os.path.join(bdir, 'rootfs.img'), 'rb').read()

    for name in FAILPOINTS:
        if name in kernel:
            sys.exit('mkrelease: this kernel has /dev/%s: built with FAULTTEST=1, never a release'
                     % name.decode())

    app_off, app_size = table['ota_0']
    fs_off, fs_size = table['rootfs0']
    data_off, data_size = table['data']
    if len(kernel) > app_size or len(rootfs) > fs_size:
        sys.exit('mkrelease: kernel or rootfs larger than its partition')
    if flash[app_off:app_off + len(kernel)] != kernel:
        sys.exit('mkrelease: flash.bin does not hold this kernel.bin at 0x%x' % app_off)
    if flash[fs_off:fs_off + len(rootfs)] != rootfs:
        sys.exit('mkrelease: flash.bin does not hold this rootfs.img at 0x%x' % fs_off)
    if data_off + data_size > len(flash):
        sys.exit('mkrelease: the data partition ends past flash.bin')
    if flash[data_off:] != b'\xff' * (len(flash) - data_off):
        sys.exit('mkrelease: flash.bin is not erased from the data partition on')

    boot = flash[:app_off].rstrip(b'\xff')
    boot += b'\xff' * ((-len(boot)) % 16)   # keep it 16-byte aligned
    parts = [
        {'name': 'boot', 'file': 'boot.bin', 'offset': 0, 'data': boot},
        {'name': 'kernel', 'file': 'kernel.bin', 'offset': app_off, 'data': kernel},
        {'name': 'rootfs', 'file': 'rootfs.img', 'offset': fs_off, 'data': rootfs},
    ]
    # the two images the web flasher writes, rebuilt from the parts
    if assemble(parts, len(flash)) != flash:
        sys.exit('mkrelease: install image from the parts != flash.bin')
    if assemble(parts, data_off) != flash[:data_off]:
        sys.exit('mkrelease: update image from the parts != flash.bin[:data]')

    commit = git('rev-parse', 'HEAD')
    stamp = git('show', '-s', '--format=%cI', 'HEAD') or time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())
    full = 'inferno-sticky-flash.bin' if a.board == 'reterminal-sticky' else 'inferno-%s-flash.bin' % a.board
    manifest = {
        'name': 'InfernoOS for the reTerminal Sticky' if a.board == 'reterminal-sticky' else 'InfernoOS for ' + a.board,
        'board': a.board,
        'chip': 'ESP32-S3',
        'version': a.tag or ('git-' + commit[:8] if commit else 'dev'),
        'commit': commit,
        'date': stamp,
        'flags': a.flags,
        'flash_size': len(flash),
        'flash_mode': 'dio',
        'parts': [{'name': p['name'], 'file': p['file'], 'offset': p['offset'],
                   'size': len(p['data']), 'sha256': sha256(p['data'])} for p in parts],
        'data': {'offset': data_off, 'size': data_size},
        'install': {'length': len(flash), 'sha256': sha256(flash)},
        'update': {'length': data_off, 'sha256': sha256(flash[:data_off])},
        'image': {'file': full, 'size': len(flash), 'sha256': sha256(flash)},
    }

    if os.path.isdir(a.out):
        shutil.rmtree(a.out)
    os.makedirs(a.out)
    for p in parts:
        open(os.path.join(a.out, p['file']), 'wb').write(p['data'])
    open(os.path.join(a.out, full), 'wb').write(flash)
    with open(os.path.join(a.out, 'manifest.json'), 'w') as f:
        json.dump(manifest, f, indent=2)
        f.write('\n')
    names = sorted(os.listdir(a.out))
    with open(os.path.join(a.out, 'SHA256SUMS'), 'w') as f:
        for n in names:
            f.write('%s  %s\n' % (sha256(open(os.path.join(a.out, n), 'rb').read()), n))
    for n in names + ['SHA256SUMS']:
        print('mkrelease: %-26s %9d' % (n, os.path.getsize(os.path.join(a.out, n))))


if __name__ == '__main__':
    main()
