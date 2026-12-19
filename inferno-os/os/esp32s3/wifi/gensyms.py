#!/usr/bin/env python3
"""Gera wifi/syms_stubs.S: trampolins windowed para os 28 simbolos
externos que o blob de WiFi precisa e que nao sao da ROM.

Mesmo problema da vtable (ver osi_stubs.S): o blob chama com a ABI
windowed (`call8`, args 1..6 em a10..a15 = a2..a7 do chamado) e as nossas
implementacoes sao call0.  O trampolim gira a janela com `entry`, guarda o
retorno, copia os argumentos 7+ 16 bytes para baixo, chama a
implementacao e devolve com `retw`.

Os simbolos de libc/soft-float (memcpy, memset, str*, __divdf3, ...) NAO
aparecem aqui: wifi/extract.py renomeia a referencia do blob para
`rom_<nome>` e wifi/rom.ld aponta para o stub da ROM -- o blob continua
usando a implementacao da ROM (windowed) e o kernel fica com o libkern
(call0).
"""

import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))

# (simbolo do blob, implementacao call0, palavras de pilha a copiar)
SYMS = [
    ('net80211_printf', 'wifi_printf_net80211', 4),
    ('pp_printf', 'wifi_printf_pp', 4),
    ('phy_printf', 'wifi_printf_phy', 4),
    ('puts', 'wifi_puts', 0),
    ('sprintf', 'wifi_sprintf', 4),
    ('hexstr2bin', 'wifi_hexstr2bin', 0),
    ('phy_enter_critical', 'wifi_enter_critical', 0),
    ('phy_exit_critical', 'wifi_exit_critical', 0),
    ('coex_pti_print', 'wifi_noop', 0),
    # mesh/espnow: a Fase A nao puxa libmesh/libespnow (180 KB), entao os
    # 14 simbolos viram stub.  Se algum caminho de mesh rodar, ele
    # devolve 0/NULL e o chamador decide.
    ('mesh_clear_parent_candidate', 'wifi_stub0', 0),
    ('mesh_get_parent_candidate', 'wifi_stub0', 0),
    ('mesh_get_parent_monitor_config', 'wifi_stub0', 0),
    ('mesh_get_rssi_threshold', 'wifi_stub0', 0),
    ('mesh_set_ie_crypto_config', 'wifi_stub0', 0),
    ('mesh_set_parent_candidate', 'wifi_stub0', 0),
    ('mesh_set_parent_monitor_config', 'wifi_stub0', 0),
    ('mesh_set_rssi_threshold', 'wifi_stub0', 0),
    ('mt_get_peer_info', 'wifi_stub0', 0),
    ('ieee80211_init_mesh_assoc_ie', 'wifi_stub0', 0),
    ('ieee80211_vnd_mesh_quick_get', 'wifi_stub0', 0),
    ('ieee80211_vnd_mesh_quick_set', 'wifi_stub0', 0),
    ('ieee80211_vnd_mesh_roots_get', 'wifi_stub0', 0),
    ('ieee80211_vnd_mesh_roots_set', 'wifi_stub0', 0),
]


def main():
    L = []
    L.append('/* GERADO por wifi/gensyms.py -- nao editar.')
    L.append(' *')
    L.append(' * Um trampolim windowed->call0 por simbolo externo do blob.')
    L.append(' * Ver o cabecalho de osi_stubs.S para o porque do `entry` e da')
    L.append(' * copia dos argumentos de pilha (16 bytes).')
    L.append(' *')
    L.append(' * Weak: with BLE=1 the BLE baseband blob (libbtbb) defines some of')
    L.append(' * these names for real (coex_pti_print), and its definition wins.')
    L.append(' */')
    L.append('')
    L.append('\t.section .text.wifisyms, "ax"')
    L.append('\t.align 4')
    L.append('')
    L.append('/* tabela de enderecos das implementacoes */')
    L.append('.Lsymimpl:')
    for name, impl, _ in SYMS:
        L.append('\t.word\t%s\t/* %s */' % (impl, name))
    L.append('')
    for i, (name, impl, k) in enumerate(SYMS):
        L.append('\t.align 4')
        L.append('\t.weak\t%s' % name)
        L.append('%s:' % name)
        L.append('\tentry\ta1, 16')
        L.append('\tmov\ta12, a0')
        for j in range(k):
            L.append('\tl32i\ta8, a1, %d' % (16 + 4 * j))
            L.append('\ts32i\ta8, a1, %d' % (4 * j))
        L.append('\tl32r\ta8, .Lsymimpl+%d' % (4 * i))
        L.append('\tcallx0\ta8')
        L.append('\tmov\ta0, a12')
        L.append('\tretw.n')
        L.append('')
    out = os.path.join(HERE, 'syms_stubs.S')
    open(out, 'w').write('\n'.join(L).rstrip('\n') + '\n')
    print('wifi/gensyms.py: %s (%d simbolos)' % (out, len(SYMS)))
    for name, impl, k in SYMS:
        if impl in ('wifi_noop', 'wifi_stub0') and name not in (
                'coex_pti_print',):
            pass
    return 0


if __name__ == '__main__':
    sys.exit(main())
