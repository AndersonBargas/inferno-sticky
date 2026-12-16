#!/usr/bin/env python3
"""Gera o esqueleto do shim do WiFi a partir do cabecalho do IDF.

Fonte autoritativa (nao editamos os blobs):

    esp-idf/components/esp_wifi/include/esp_private/wifi_os_adapter.h

E' o mesmo cabecalho que o IDF usa para montar `g_wifi_osi_funcs` em
components/esp_wifi/esp32s3/esp_adapter.c.  O pre-processamento aqui e'
proposital e minimo: o arquivo so' tem quatro condicionais, todas sobre
o alvo, e para o ESP32-S3 o resultado e' a lista de 120 campos (119
ponteiros + `_version`) que o recon conferiu contra o binario:

    [a2+0x000] = _version  (compara com 8)
    [a2+0x174] = _wifi_zalloc  (slot 93)
    [a2+0x1dc] = _magic    (slot 119, 0xDEADBEAF)

Saidas (todas geradas, nenhuma editada a mao):

    osi.h        struct wifi_osi_funcs_t + nomes dos slots + asserts
    osi_stubs.S  um trampolim windowed->call0 por slot (118)
    osi_vtable.c o `g_wifi_osi_funcs` preenchido (posicional, com
                 comentario por slot) + a tabela de nomes

O mapeamento slot -> implementacao esta' em IMPL, abaixo: slots que nao
estao la' caem em `osi_stub_null` (loga uma vez e devolve 0).
"""

import os
import re
import sys

VERSION = 8
MAGIC = 0xDEADBEAF

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..'))
HDR = os.path.join(ROOT, 'esp-idf', 'components', 'esp_wifi', 'include',
                   'esp_private', 'wifi_os_adapter.h')

# Alvo: ESP32-S3.  Os simbolos que o cabecalho testa, com o valor que o
# sdkconfig do S3 teria.
CFG = {
    'CONFIG_IDF_TARGET_ESP32': 0,
    'CONFIG_IDF_TARGET_ESP32S2': 0,
    'CONFIG_IDF_TARGET_ESP32C6': 0,
    'CONFIG_IDF_TARGET_ESP32C5': 0,
    'CONFIG_IDF_TARGET_ESP32C61': 0,
    'CONFIG_ESP_WIFI_TARGET_ESP32': 0,
    'CONFIG_SOC_WIFI_HE_SUPPORT': 0,
}

# slot -> funcao C que implementa.  Tudo o que nao aparece aqui vira
# osi_stub_null (log unico + 0).  Ver osi.c.
IMPL = {
    '_env_is_chip': 'osi_env_is_chip',
    '_set_intr': 'osi_set_intr',
    '_clear_intr': 'osi_clear_intr',
    '_set_isr': 'osi_set_isr',
    '_ints_on': 'osi_ints_on',
    '_ints_off': 'osi_ints_off',
    '_is_from_isr': 'osi_is_from_isr',
    '_spin_lock_create': 'osi_spin_lock_create',
    '_spin_lock_delete': 'osi_spin_lock_delete',
    '_wifi_int_disable': 'osi_wifi_int_disable',
    '_wifi_int_restore': 'osi_wifi_int_restore',
    '_task_yield_from_isr': 'osi_task_yield_from_isr',
    '_semphr_create': 'osi_semphr_create',
    '_semphr_delete': 'osi_semphr_delete',
    '_semphr_take': 'osi_semphr_take',
    '_semphr_give': 'osi_semphr_give',
    '_wifi_thread_semphr_get': 'osi_wifi_thread_semphr_get',
    '_mutex_create': 'osi_mutex_create',
    '_recursive_mutex_create': 'osi_recursive_mutex_create',
    '_mutex_delete': 'osi_mutex_delete',
    '_mutex_lock': 'osi_mutex_lock',
    '_mutex_unlock': 'osi_mutex_unlock',
    '_queue_create': 'osi_queue_create',
    '_queue_delete': 'osi_queue_delete',
    '_queue_send': 'osi_queue_send',
    '_queue_send_from_isr': 'osi_queue_send_from_isr',
    '_queue_send_to_back': 'osi_queue_send',
    '_queue_send_to_front': 'osi_queue_send_front',
    '_queue_recv': 'osi_queue_recv',
    '_queue_msg_waiting': 'osi_queue_msg_waiting',
    '_event_group_create': 'osi_event_group_create',
    '_event_group_delete': 'osi_event_group_delete',
    '_event_group_set_bits': 'osi_event_group_set_bits',
    '_event_group_clear_bits': 'osi_event_group_clear_bits',
    '_event_group_wait_bits': 'osi_event_group_wait_bits',
    '_task_create_pinned_to_core': 'osi_task_create_pinned',
    '_task_create': 'osi_task_create',
    '_task_delete': 'osi_task_delete',
    '_task_delay': 'osi_task_delay',
    '_task_ms_to_tick': 'osi_task_ms_to_tick',
    '_task_get_current_task': 'osi_task_get_current',
    '_task_get_max_priority': 'osi_task_get_max_priority',
    '_malloc': 'osi_malloc',
    '_free': 'osi_free',
    '_event_post': 'osi_event_post',
    '_get_free_heap_size': 'osi_get_free_heap_size',
    '_rand': 'osi_rand',
    '_dport_access_stall_other_cpu_start_wrap': 'osi_noop',
    '_dport_access_stall_other_cpu_end_wrap': 'osi_noop',
    '_wifi_apb80m_request': 'osi_noop',
    '_wifi_apb80m_release': 'osi_noop',
    '_phy_disable': 'osi_phy_disable',
    '_phy_enable': 'osi_phy_enable',
    '_phy_update_country_info': 'osi_phy_update_country_info',
    '_read_mac': 'osi_read_mac',
    '_timer_arm': 'osi_timer_arm',
    '_timer_disarm': 'osi_timer_disarm',
    '_timer_done': 'osi_timer_done',
    '_timer_setfn': 'osi_timer_setfn',
    '_timer_arm_us': 'osi_timer_arm_us',
    '_wifi_reset_mac': 'osi_wifi_reset_mac',
    '_wifi_clock_enable': 'osi_wifi_clock_enable',
    '_wifi_clock_disable': 'osi_wifi_clock_disable',
    '_wifi_rtc_enable_iso': 'osi_noop',
    '_wifi_rtc_disable_iso': 'osi_noop',
    '_esp_timer_get_time': 'osi_esp_timer_get_time',
    '_nvs_set_i8': 'osi_nvs_set_i8',
    '_nvs_get_i8': 'osi_nvs_get_i8',
    '_nvs_set_u8': 'osi_nvs_set_u8',
    '_nvs_get_u8': 'osi_nvs_get_u8',
    '_nvs_set_u16': 'osi_nvs_set_u16',
    '_nvs_get_u16': 'osi_nvs_get_u16',
    '_nvs_open': 'osi_nvs_open',
    '_nvs_close': 'osi_nvs_close',
    '_nvs_commit': 'osi_nvs_commit',
    '_nvs_set_blob': 'osi_nvs_set_blob',
    '_nvs_get_blob': 'osi_nvs_get_blob',
    '_nvs_erase_key': 'osi_nvs_erase_key',
    '_get_random': 'osi_get_random',
    '_get_time': 'osi_get_time',
    '_random': 'osi_random',
    '_slowclk_cal_get': 'osi_slowclk_cal_get',
    '_log_write': 'osi_log_write',
    '_log_writev': 'osi_log_writev',
    '_log_timestamp': 'osi_log_timestamp',
    '_malloc_internal': 'osi_malloc_internal',
    '_realloc_internal': 'osi_realloc_internal',
    '_calloc_internal': 'osi_calloc_internal',
    '_zalloc_internal': 'osi_zalloc_internal',
    '_wifi_malloc': 'osi_malloc',
    '_wifi_realloc': 'osi_realloc',
    '_wifi_calloc': 'osi_calloc',
    '_wifi_zalloc': 'osi_zalloc',
    '_wifi_create_queue': 'osi_wifi_create_queue',
    '_wifi_delete_queue': 'osi_wifi_delete_queue',
    '_coex_schm_interval_get': 'osi_stub_zero',
    '_coex_schm_curr_period_get': 'osi_stub_zero',
    '_coex_schm_flexible_period_get': 'osi_coex_flexible_period_get',
}

# Numero de palavras de argumentos na pilha a copiar no trampolim.  Padrao:
# max(0, nargs-6).  Funcoes variadicas nao tem aridade fixa: copiamos 4
# palavras (16 B, o quadro minimo) -- o que sobra e' lixo inofensivo, ja'
# que o printf so' le os argumentos que o formato pede.
NSTACK_OVERRIDE = {
    '_log_write': 4,
    '_log_writev': 0,	# o 4o argumento e' um va_list (ponteiro), sem pilha
}


def preprocess(text):
    """Resolve #if/#elif/#else/#endif do cabecalho para o alvo S3."""
    out = []
    stack = []		# pilhas de (ativo_agora, ja_tomou_um_ramo)
    active = True
    for line in text.splitlines():
        s = line.strip()
        m = re.match(r'#\s*(if|ifdef|ifndef|elif|else|endif)\b(.*)', s)
        if m:
            kind, rest = m.group(1), m.group(2).strip()
            if kind in ('if', 'ifdef', 'ifndef'):
                if kind == 'if':
                    val = evalcond(rest)
                else:
                    name = rest.split()[0] if rest else ''
                    val = bool(CFG.get(name, 0))
                    if kind == 'ifndef':
                        val = not val
                stack.append([active, val])
                active = active and val
            elif kind == 'elif':
                parent = stack[-1]
                val = (not parent[1]) and evalcond(rest)
                parent[1] = parent[1] or val
                active = parent[0] and val
            elif kind == 'else':
                parent = stack[-1]
                val = not parent[1]
                parent[1] = True
                active = parent[0] and val
            elif kind == 'endif':
                parent = stack.pop()
                active = parent[0]
            continue
        if active:
            out.append(line)
    return '\n'.join(out)


def evalcond(expr):
    e = expr
    e = re.sub(r'defined\s*\(\s*(\w+)\s*\)', lambda m: str(CFG.get(m.group(1), 0)), e)
    for k, v in CFG.items():
        e = re.sub(r'\b' + k + r'\b', str(v), e)
    e = e.replace('&&', ' and ').replace('||', ' or ')
    e = re.sub(r'!(?!=)', ' not ', e)
    try:
        return bool(eval(e, {'__builtins__': {}}, {}))
    except Exception as exc:
        raise SystemExit('condicao nao suportada: %r (%s)' % (expr, exc))


FIELD_RE = re.compile(
    r'^\s*(?P<ret>(?:[A-Za-z_]\w*\s*\*?|\*)\s*(?:\(\s*\*\s*\w+\s*\))?[^;]*?)'
    r'\(\s*\*\s*(?P<name>\w+)\s*\)\s*\((?P<params>[^;]*)\)\s*;', re.S)
PLAIN_RE = re.compile(r'^\s*(?P<type>[A-Za-z_][\w ]*?)\s+(?P<name>\w+)\s*;\s*$')


def parse(text):
    body = text.split('typedef struct wifi_osi_funcs_t {', 1)[1]
    body = body.split('} wifi_osi_funcs_t;', 1)[0]
    fields = []
    for raw in body.split('\n'):
        line = raw.strip()
        if not line or line.startswith('/*') or line.startswith('*') or line.startswith('//'):
            continue
        m = FIELD_RE.match(line)
        if m:
            params = m.group('params').strip()
            fields.append(dict(kind='fn', name=m.group('name'),
                               params=params, ret=m.group('ret').strip()))
            continue
        m = PLAIN_RE.match(line)
        if m:
            fields.append(dict(kind='plain', name=m.group('name'),
                               type=m.group('type').strip(), params='', ret=''))
            continue
        raise SystemExit('campo nao reconhecido: %r' % line)
    return fields


def nargs(f):
    if f['kind'] != 'fn':
        return 0
    p = f['params']
    if p in ('', 'void'):
        return 0
    if '...' in p:
        return 6	# variadica: 6 fixos no maximo (ver NSTACK_OVERRIDE)
    return len([x for x in p.split(',') if x.strip()])


def nstack(f):
    if f['name'] in NSTACK_OVERRIDE:
        return NSTACK_OVERRIDE[f['name']]
    return max(0, nargs(f) - 6)


INFERNO_TYPES = [
    ('int32_t', 'int'),
    ('uint32_t', 'uint'),
    ('uint8_t', 'uchar'),
    ('int8_t', 'char'),
    ('uint16_t', 'ushort'),
    ('int16_t', 'short'),
    ('int64_t', 'vlong'),
    ('uint64_t', 'uvlong'),
    ('size_t', 'ulong'),
    ('bool', 'int'),
]


def ftype(t):
    """Traduz os tipos do cabecalho do IDF para os do Inferno (u.h).

    O layout nao muda: todo campo e' ponteiro de 4 B (ou int/vlong).
    O `-nostdinc` do kernel nao tem stdint/stdbool/stddef."""
    for a, b in INFERNO_TYPES:
        t = re.sub(r'\b' + a + r'\b', b, t)
    return t


def emit_struct(fields):
    L = []
    L.append('/* GERADO por wifi/gen.py a partir de')
    L.append(' * esp-idf/components/esp_wifi/include/esp_private/wifi_os_adapter.h')
    L.append(' * (alvo ESP32-S3).  Nao editar: rode `make wifi-gen`. */')
    L.append('#ifndef _WIFI_OSI_H_')
    L.append('#define _WIFI_OSI_H_')
    L.append('')
    L.append('/* Precisa de <u.h> antes (tipos e va_list do Inferno). */')
    L.append('')
    L.append('#define WIFI_OSI_VERSION	0x00000008')
    L.append('#define WIFI_OSI_MAGIC		0xDEADBEAF')
    L.append('#define WIFI_OSI_NSLOTS		%d' % len(fields))
    L.append('')
    L.append('typedef struct wifi_osi_funcs_t {')
    for i, f in enumerate(fields):
        if f['kind'] == 'plain':
            L.append('\t%-16s %-34s /* %3d */' % (ftype(f['type']), f['name'] + ';', i))
        else:
            decl = '%s (*%s)(%s);' % (ftype(f['ret']), f['name'], ftype(f['params'] or 'void'))
            L.append('\t%-72s /* %3d */' % (decl, i))
    L.append('} wifi_osi_funcs_t;')
    L.append('')
    L.append('extern wifi_osi_funcs_t g_wifi_osi_funcs;')
    L.append('extern char *wifi_osi_name[WIFI_OSI_NSLOTS];')
    L.append('extern char *wifi_osi_implname[WIFI_OSI_NSLOTS];')
    L.append('extern int wifi_osi_lastslot;')
    L.append('extern uint wifi_osi_calls[WIFI_OSI_NSLOTS];')
    L.append('')
    L.append('/* O layout e contrato: o blob le a versao em +0 e o magic em')
    L.append(' * +0x1dc (wifi_osi_funcs_register, ieee80211_api.o).  Estes')
    L.append(' * typedefs quebram o build se o cabecalho do IDF mudar. */')
    L.append('#define WIFI_OFS(T, m) ((int)((char*)&(((T*)0)->m) - (char*)0))')
    L.append('typedef char wifi_osi_check_size[sizeof(wifi_osi_funcs_t) == 480 ? 1 : -1];')
    L.append('typedef char wifi_osi_check_magic[WIFI_OFS(wifi_osi_funcs_t, _magic) == 0x1dc ? 1 : -1];')
    L.append('typedef char wifi_osi_check_zalloc[WIFI_OFS(wifi_osi_funcs_t, _wifi_zalloc) == 0x174 ? 1 : -1];')
    L.append('')
    L.append('#endif')
    return '\n'.join(L)


def emit_stubs(fields):
    L = []
    L.append('/* GERADO por wifi/gen.py -- nao editar.')
    L.append(' *')
    L.append(' * Um trampolim por slot da vtable.  O chamador e o blob, que')
    L.append(' * usa a ABI WINDOWED: `callx8` poe a rotacao em PS.CALLINC e o')
    L.append(' * retorno em a0; quem gira a janela e o `entry` do chamado.')
    L.append(' * Ou seja: um slot da vtable NAO pode ser uma funcao call0 --')
    L.append(' * o `retw` do nosso lado e o `retw` do blob precisam da mesma')
    L.append(' * janela.  Cada trampolim:')
    L.append(' *')
    L.append(' *	entry a1, 16		gira a janela (CALLINC), reserva 16 B')
    L.append(' *	mov  a12, a0		guarda o retorno do blob (a12 e')
    L.append(' *				scratch no nosso lado da janela)')
    L.append(' *	movi a8, N / store	osi_lastslot = N (diagnostico)')
    L.append(' *	l32i/s32i		copia args 7+ de 16(a1) p/ 0(a1)')
    L.append(' *	l32r/callx0 impl	chamada call0 (o kernel e call0)')
    L.append(' *	mov  a0, a12 / retw.n	devolve para a janela do blob')
    L.append(' *')
    L.append(' * A copia dos argumentos de pilha: para o call0 o chamado le os')
    L.append(' * argumentos 7+ em a1 (no entry), e o nosso a1 depois do `entry`')
    L.append(' * esta 16 bytes abaixo do a1 do blob, onde os argumentos')
    L.append(' * estao de verdade (a ABI windowed os poe em 0(a1_chamador) e')
    L.append(' * o chamado os le em `framesize + 0(a1)`).  Sem a copia o 7o')
    L.append(' * argumento sairia 16 bytes acima.  So os slots com mais de')
    L.append(' * 6 argumentos (e os variadicos) pagam a copia.')
    L.append(' */')
    L.append('')
    L.append('\t.section .text.wifistubs, "ax"')
    L.append('\t.align 4')
    L.append('')
    L.append('\t.globl\twifi_osi_lastslot')
    L.append('.Lslotvar:')
    L.append('\t.word\twifi_osi_lastslot')
    L.append('.Lcounts:')
    L.append('\t.word\twifi_osi_calls')
    L.append('.Ltracer:')
    L.append('\t.word\twifi_trace_slot')
    L.append('.Ltracerout:')
    L.append('\t.word\twifi_trace_slot_out')
    L.append('')
    fns = [f for f in fields if f['kind'] == 'fn']
    L.append('/* tabela de enderecos das implementacoes (literal pool unico).')
    L.append(' * O indice no pool NAO e o indice do slot: `_version` e `_magic`')
    L.append(' * sao campos comuns e nao entram no pool.  Cada trampolim usa')
    L.append(' * o indice do pool, contado apenas nos campos-funcao (o off-by-one')
    L.append(' * aqui despacha o slot N para a implementacao de N+1 -- foi o')
    L.append(' * que o teste WIFI=2 pegou no QEMU). */')
    L.append('\t.align 4')
    L.append('.Limpl:')
    pool = 0
    for i, f in enumerate(fields):
        if f['kind'] != 'fn':
            continue
        L.append('\t.word\t%s\t/* pool %3d = slot %3d %s */' %
                 (IMPL.get(f['name'], 'osi_stub_null'), pool, i, f['name']))
        pool += 1
    L.append('')
    pool = 0
    for i, f in enumerate(fields):
        if f['kind'] != 'fn':
            continue
        k = nstack(f)
        L.append('\t.align 4')
        L.append('\t.globl\twstub_%d' % i)
        L.append('wstub_%d:' % i)
        L.append('\tentry\ta1, 16')
        L.append('\tmov\ta12, a0')
        L.append('\tmovi\ta8, %d' % i)
        L.append('\tl32r\ta9, .Lslotvar')
        L.append('\ts32i\ta8, a9, 0')
        L.append('\tl32r\ta9, .Lcounts')
        L.append('\taddi\ta10, a9, %d' % (4 * i))
        L.append('\tl32i\ta8, a10, 0')
        L.append('\taddi\ta8, a8, 1')
        L.append('\ts32i\ta8, a10, 0')
        for j in range(k):
            L.append('\tl32i\ta8, a1, %d' % (16 + 4 * j))
            L.append('\ts32i\ta8, a1, %d' % (4 * j))
        L.append('#ifdef WIFITRACE')
        L.append('\t/* traco de boot (ate o scheduler existir): entrada do slot */')
        L.append('\t/* + RA do blob, para achar o ponto exato. */')
        L.append('\tl32r\ta8, .Ltracer')
        L.append('\tcallx0\ta8')
        L.append('#endif')
        L.append('\tl32r\ta8, .Limpl+%d' % (4 * pool))
        L.append('\tcallx0\ta8')
        L.append('#ifdef WIFITRACE')
        L.append('\tl32r\ta8, .Ltracerout')
        L.append('\tcallx0\ta8')
        L.append('#endif')
        L.append('\tmov\ta0, a12')
        L.append('\tretw.n')
        L.append('')
        pool += 1
    return '\n'.join(L)


def emit_vtable(fields):
    L = []
    L.append('/* GERADO por wifi/gen.py -- nao editar.')
    L.append(' *')
    L.append(' * Preenchimento POSICIONAL (a ordem e a do cabecalho do IDF);')
    L.append(' * cada linha tem o indice e o nome para conferir na revisao.')
    L.append(' * Os slots que ainda nao tem implementacao apontam para')
    L.append(' * wstub_N -> osi_stub_null, que loga uma vez por slot. */')
    L.append('')
    L.append('#include "u.h"')
    L.append('#include "osi.h"')
    L.append('')
    L.append('/* os trampolins de osi_stubs.S */')
    for i, f in enumerate(fields):
        if f['kind'] == 'fn':
            L.append('extern void wstub_%d(void);' % i)
    L.append('')
    L.append('char *wifi_osi_name[WIFI_OSI_NSLOTS] = {')
    for i, f in enumerate(fields):
        L.append('\t[%3d] = "%s",' % (i, f['name']))
    L.append('};')
    L.append('')
    L.append('/* quantas vezes cada slot foi chamado (diagnostico) */')
    L.append('uint wifi_osi_calls[WIFI_OSI_NSLOTS];')
    L.append('')
    L.append('char *wifi_osi_implname[WIFI_OSI_NSLOTS] = {')
    for i, f in enumerate(fields):
        if f['kind'] != 'fn':
            L.append('\t[%3d] = nil,' % i)
        elif f['name'] in IMPL:
            L.append('\t[%3d] = "%s",' % (i, IMPL[f['name']]))
        else:
            L.append('\t[%3d] = nil,' % i)
    L.append('};')
    L.append('')
    L.append('wifi_osi_funcs_t g_wifi_osi_funcs = {')
    for i, f in enumerate(fields):
        if f['name'] == '_version':
            L.append('\t%3d,	/* %s */' % (VERSION, f['name']))
        elif f['name'] == '_magic':
            L.append('\t0x%08X,	/* %s */' % (MAGIC, f['name']))
        else:
            L.append('\twstub_%d,	/* %3d %s */' % (i, i, f['name']))
    L.append('};')
    return '\n'.join(L)


def main():
    text = preprocess(open(HDR).read())
    fields = parse(text)
    names = [f['name'] for f in fields]
    if len(fields) != 120:
        raise SystemExit('esperava 120 campos, achei %d' % len(fields))
    if names[0] != '_version' or names[-1] != '_magic':
        raise SystemExit('primeiro/ultimo campo inesperados: %s %s' % (names[0], names[-1]))
    if names.index('_wifi_zalloc') != 93:
        raise SystemExit('_wifi_zalloc no slot %d (esperava 93)' % names.index('_wifi_zalloc'))
    missing = [n for n in IMPL if n not in names]
    if missing:
        raise SystemExit('IMPL com nome que nao existe no cabecalho: %s' % missing)
    for fname, content in (('osi.h', emit_struct(fields)),
                           ('osi_stubs.S', emit_stubs(fields)),
                           ('osi_vtable.c', emit_vtable(fields))):
        path = os.path.join(HERE, fname)
        with open(path, 'w') as fp:
            fp.write(content.rstrip('\n') + '\n')
        print('wifi/gen.py: %s (%d linhas)' % (path, content.count('\n') + 1))


if __name__ == '__main__':
    main()
