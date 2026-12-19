#!/usr/bin/env python3
"""Generate the BLE controller's OS shim skeleton from IDF's source.

Authoritative source (the blobs are not edited):

    esp-idf/components/bt/controller/esp32c3/bt.c   (struct osi_funcs_t)

The ESP32-S3 runs the C3-family BLE controller (libbtdm_app.a), and that
file is where IDF fills the table it hands to btdm_osi_funcs_register().
Version 0x0001000B, magic 0xFADEBEAD, 63 words: _magic, _version and 61
function pointers.

Outputs (all generated, none edited by hand):

    btosi.h        struct bt_osi_funcs_t + slot names + layout asserts
    btosi_stubs.S  one windowed->call0 trampoline per implemented slot
    btosi_vtable.c the filled `bt_osi_funcs` (positional, one comment per
                   slot) + the name table

The mapping slot -> implementation is IMPL below.  A slot mapped to None
is NULL in the table, as IDF leaves it (the controller tests those).
Slots not in IMPL fall into bt_stub_null (logs once, returns 0).
"""

import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..'))
SRC = os.path.join(ROOT, 'esp-idf', 'components', 'bt', 'controller',
                   'esp32c3', 'bt.c')

VERSION = 0x0001000B
MAGIC = 0xFADEBEAD

# slot -> C function (call0) that implements it; None -> NULL, as in IDF.
IMPL = {
    '_interrupt_alloc': 'bt_interrupt_alloc',
    '_interrupt_free': 'bt_interrupt_free',
    '_interrupt_handler_set_rsv': None,
    '_global_intr_disable': 'bt_global_intr_disable',
    '_global_intr_restore': 'bt_global_intr_restore',
    '_task_yield': 'bt_noop',
    '_task_yield_from_isr': 'bt_noop',
    '_semphr_create': 'osi_semphr_create',
    '_semphr_delete': 'osi_semphr_delete',
    '_semphr_take_from_isr': 'bt_semphr_take_from_isr',
    '_semphr_give_from_isr': 'bt_semphr_give_from_isr',
    '_semphr_take': 'bt_semphr_take',
    '_semphr_give': 'osi_semphr_give',
    '_mutex_create': 'osi_mutex_create',
    '_mutex_delete': 'osi_mutex_delete',
    '_mutex_lock': 'osi_mutex_lock',
    '_mutex_unlock': 'osi_mutex_unlock',
    '_queue_create': 'osi_queue_create',
    '_queue_delete': 'osi_queue_delete',
    '_queue_send': 'bt_queue_send',
    '_queue_send_from_isr': 'osi_queue_send_from_isr',
    '_queue_recv': 'bt_queue_recv',
    '_queue_recv_from_isr': 'bt_queue_recv_from_isr',
    '_task_create': 'osi_task_create_pinned',
    '_task_delete': 'osi_task_delete',
    '_is_in_isr': 'osi_is_from_isr',
    '_cause_sw_intr_to_core': None,
    '_malloc': 'osi_malloc',
    '_malloc_internal': 'bt_malloc_internal',
    '_free': 'bt_free',
    '_read_efuse_mac': 'bt_read_efuse_mac',
    '_srand': 'bt_noop',
    '_rand': 'osi_rand',
    '_btdm_lpcycles_2_hus': 'bt_lpcycles_2_hus',
    '_btdm_hus_2_lpcycles': 'bt_hus_2_lpcycles',
    '_btdm_sleep_check_duration': 'bt_zero',
    '_btdm_sleep_enter_phase1': 'bt_noop',
    '_btdm_sleep_enter_phase2': 'bt_noop',
    '_btdm_sleep_exit_phase1': None,
    '_btdm_sleep_exit_phase2': None,
    '_btdm_sleep_exit_phase3': 'bt_noop',
    '_coex_wifi_sleep_set': 'bt_noop',
    '_coex_core_ble_conn_dyn_prio_get': None,
    '_coex_schm_register_btdm_callback': 'bt_zero',
    '_coex_schm_status_bit_set': 'bt_noop',
    '_coex_schm_status_bit_clear': 'bt_noop',
    '_coex_schm_interval_get': 'bt_zero',
    '_coex_schm_curr_period_get': 'bt_one',
    '_coex_schm_curr_phase_get': 'bt_zero',
    '_interrupt_enable': 'bt_interrupt_enable',
    '_interrupt_disable': 'bt_interrupt_disable',
    '_esp_hw_power_down': 'bt_noop',
    '_esp_hw_power_up': 'bt_noop',
    '_ets_backup_dma_copy': 'bt_noop',
    '_malloc_retention': 'bt_malloc_internal',
    '_ets_delay_us': 'bt_delay_us',
    '_btdm_rom_table_ready': 'bt_rom_table_ready',
    '_coex_bt_wakeup_request': 'bt_zero',
    '_coex_bt_wakeup_request_end': 'bt_noop',
    '_get_time_us': 'bt_get_time_us',
    '_assert': 'bt_assert',
}

FIELD_RE = re.compile(r'^\s*(?P<ret>[^(]*?)\s*\(\s*\*\s*(?P<name>\w+)\s*\)\s*\((?P<params>[^;]*)\)\s*;')
PLAIN_RE = re.compile(r'^\s*(?P<type>[A-Za-z_][\w ]*?)\s+(?P<name>\w+)\s*;')

TYPES = [
    ('int32_t', 'int'), ('uint32_t', 'uint'), ('uint8_t', 'uchar'),
    ('uint16_t', 'ushort'), ('int64_t', 'vlong'), ('size_t', 'ulong'),
    ('bool', 'int'), ('intr_handler_t', 'void*'),
]


def ftype(t):
    for a, b in TYPES:
        t = re.sub(r'\b' + a + r'\b', b, t)
    return t


def parse(text):
    body = text.split('struct osi_funcs_t {', 1)[1].split('};', 1)[0]
    fields = []
    for raw in body.split('\n'):
        line = re.sub(r'/\*.*?\*/', '', raw).strip()
        if not line:
            continue
        if line.startswith('#'):
            raise SystemExit('gen: conditional inside osi_funcs_t: %r' % line)
        m = FIELD_RE.match(line)
        if m:
            fields.append(dict(kind='fn', name=m.group('name'),
                               ret=m.group('ret').strip(),
                               params=m.group('params').strip()))
            continue
        m = PLAIN_RE.match(line)
        if m:
            fields.append(dict(kind='plain', name=m.group('name'),
                               type=m.group('type').strip()))
            continue
        raise SystemExit('gen: field not understood: %r' % line)
    return fields


def nargs(f):
    p = f['params']
    if p in ('', 'void'):
        return 0
    return len(p.split(','))


def emit_h(fields):
    L = ['/* GENERATED by ble/gen.py from',
         ' * esp-idf/components/bt/controller/esp32c3/bt.c (struct osi_funcs_t,',
         ' * the C3-family controller the ESP32-S3 runs).  Do not edit: run',
         ' * `make ble-gen`. */',
         '#ifndef _BT_OSI_H_',
         '#define _BT_OSI_H_',
         '',
         '#define BT_OSI_VERSION	0x%08X' % VERSION,
         '#define BT_OSI_MAGIC	0x%08X' % MAGIC,
         '#define BT_OSI_NSLOTS	%d' % len(fields),
         '',
         'typedef struct bt_osi_funcs_t {']
    for i, f in enumerate(fields):
        if f['kind'] == 'plain':
            L.append('\t%-16s %-40s /* %2d */' % (ftype(f['type']), f['name'] + ';', i))
        else:
            d = '%s (*%s)(%s);' % (ftype(f['ret']), f['name'], ftype(f['params'] or 'void'))
            L.append('\t%-70s /* %2d */' % (d, i))
    L += ['} bt_osi_funcs_t;',
          '',
          'extern bt_osi_funcs_t bt_osi_funcs;',
          'extern char *bt_osi_name[BT_OSI_NSLOTS];',
          'extern uint bt_osi_calls[BT_OSI_NSLOTS];',
          'extern int bt_osi_lastslot;',
          '',
          '/* the blob checks _magic at +0 and _version at +4; 4 bytes a slot */',
          'typedef char bt_osi_check_size[sizeof(bt_osi_funcs_t) == %d ? 1 : -1];' % (4 * len(fields)),
          '',
          '#endif']
    return '\n'.join(L)


def emit_stubs(fields):
    L = ['/* GENERATED by ble/gen.py -- do not edit.',
         ' *',
         ' * One trampoline per implemented slot, the same shape as',
         ' * wifi/osi_stubs.S (see the comment there): the controller calls',
         ' * with the WINDOWED ABI (callx8), so each slot does `entry`, saves',
         ' * the return address in a12, copies stack arguments 7+ down 16',
         ' * bytes for the call0 callee, calls the call0 implementation and',
         ' * returns with retw.  a12..a15 are callee-saved in call0, so the',
         ' * implementation hands a12 back intact.',
         ' */',
         '',
         '\t.section .text.btstubs, "ax"',
         '\t.align 4',
         '.Lslotvar:',
         '\t.word\tbt_osi_lastslot',
         '.Lcounts:',
         '\t.word\tbt_osi_calls']
    impl = [(i, f) for i, f in enumerate(fields)
            if f['kind'] == 'fn' and IMPL.get(f['name'], 'bt_stub_null') is not None]
    for k, (i, f) in enumerate(impl):
        L.append('.Limpl%d:\t.word\t%s' % (i, IMPL.get(f['name'], 'bt_stub_null')))
    L.append('')
    for i, f in impl:
        L += ['\t.align 4',
              '\t.globl\tbtstub_%d' % i,
              'btstub_%d:\t/* %s */' % (i, f['name']),
              '\tentry\ta1, 16',
              '\tmov\ta12, a0',
              '\tmovi\ta8, %d' % i,
              '\tl32r\ta9, .Lslotvar',
              '\ts32i\ta8, a9, 0',
              '\tl32r\ta9, .Lcounts',
              '\taddi\ta10, a9, %d' % (4 * i),
              '\tl32i\ta8, a10, 0',
              '\taddi\ta8, a8, 1',
              '\ts32i\ta8, a10, 0']
        for j in range(max(0, nargs(f) - 6)):
            L += ['\tl32i\ta8, a1, %d' % (16 + 4 * j),
                  '\ts32i\ta8, a1, %d' % (4 * j)]
        L += ['\tl32r\ta8, .Limpl%d' % i,
              '\tcallx0\ta8',
              '\tmov\ta0, a12',
              '\tretw.n',
              '']
    return '\n'.join(L)


def emit_vtable(fields):
    L = ['/* GENERATED by ble/gen.py -- do not edit.',
         ' *',
         ' * Positional fill, in the order of IDF\'s struct osi_funcs_t; each',
         ' * line carries the index and the name for review.  NULL where IDF',
         ' * leaves NULL. */',
         '',
         '#include "u.h"',
         '#include "btosi.h"',
         '']
    for i, f in enumerate(fields):
        if f['kind'] == 'fn' and IMPL.get(f['name'], 'bt_stub_null') is not None:
            L.append('extern void btstub_%d(void);' % i)
    L += ['', 'char *bt_osi_name[BT_OSI_NSLOTS] = {']
    for i, f in enumerate(fields):
        L.append('\t[%2d] = "%s",' % (i, f['name']))
    L += ['};', '', 'uint bt_osi_calls[BT_OSI_NSLOTS];', 'int bt_osi_lastslot = -1;', '',
          'bt_osi_funcs_t bt_osi_funcs = {']
    for i, f in enumerate(fields):
        if f['name'] == '_magic':
            L.append('\t0x%08X,\t/* %2d %s */' % (MAGIC, i, f['name']))
        elif f['name'] == '_version':
            L.append('\t0x%08X,\t/* %2d %s */' % (VERSION, i, f['name']))
        elif IMPL.get(f['name'], 'bt_stub_null') is None:
            L.append('\tnil,\t\t/* %2d %s (NULL, as in IDF) */' % (i, f['name']))
        else:
            L.append('\t(void*)btstub_%d,\t/* %2d %s -> %s */' %
                     (i, i, f['name'], IMPL.get(f['name'], 'bt_stub_null')))
    L.append('};')
    return '\n'.join(L)


def main():
    text = open(SRC).read()
    if '#define OSI_VERSION              0x%08X' % VERSION not in text:
        raise SystemExit('gen: OSI_VERSION in bt.c is not 0x%08X' % VERSION)
    fields = parse(text)
    names = [f['name'] for f in fields]
    if names[:2] != ['_magic', '_version']:
        raise SystemExit('gen: first fields %s' % names[:2])
    bad = [n for n in IMPL if n not in names]
    if bad:
        raise SystemExit('gen: IMPL names not in the struct: %s' % bad)
    miss = [n for n in names[2:] if n not in IMPL]
    if miss:
        print('gen: slots without an implementation (bt_stub_null): %s' % miss)
    for fname, content in (('btosi.h', emit_h(fields)),
                           ('btosi_stubs.S', emit_stubs(fields)),
                           ('btosi_vtable.c', emit_vtable(fields))):
        with open(os.path.join(HERE, fname), 'w') as fp:
            fp.write(content.rstrip('\n') + '\n')
        print('ble/gen.py: %s (%d slots)' % (fname, len(fields)))


if __name__ == '__main__':
    sys.exit(main())
