#!/usr/bin/env python3
"""vtable.py -- mede o uso da tabela wifi_osi_funcs_t pelos objetos do blob.

O blob nao importa FreeRTOS: toda chamada ao SO passa por
  g_osi_funcs_p -> wifi_osi_funcs_t -> slot
O padrao no disassembly e':
  l32r  aX, <literal que contem g_osi_funcs_p>
  l32i  aX, aX, 0            ; desreferencia o ponteiro
  l32i  aY, aX, OFF          ; OFF = 4*indice_do_slot
  callx8 aY

Este script reconstroi esse padrao por objeto e reporta:
  - objetos que tocam a vtable
  - numero de sitios de chamada (callx8 via slot)
  - slots distintos usados e a contagem por slot
  - slots usados dentro de uma funcao especifica (--func)

Uso: vtable.py --toolchain PREFIX --objs DIR [--out DIR] [--func NAME]
"""
import argparse, os, re, subprocess, sys, json
from collections import Counter, defaultdict

# nomes dos slots na ordem de wifi_os_adapter.h (S3: sem as entradas
# condicionais de C6/C5/C61 nem a de HE)
SLOTS_FALLBACK = """_version _env_is_chip _set_intr _clear_intr _set_isr _ints_on _ints_off
_is_from_isr _spin_lock_create _spin_lock_delete _wifi_int_disable _wifi_int_restore
_task_yield_from_isr _semphr_create _semphr_delete _semphr_take _semphr_give
_wifi_thread_semphr_get _mutex_create _recursive_mutex_create _mutex_delete
_mutex_lock _mutex_unlock _queue_create _queue_delete _queue_send
_queue_send_from_isr _queue_send_to_back _queue_send_to_front _queue_recv
_queue_msg_waiting _event_group_create _event_group_delete _event_group_set_bits
_event_group_clear_bits _event_group_wait_bits _task_create_pinned_to_core
_task_create _task_delete _task_delay _task_ms_to_tick _task_get_current_task
_task_get_max_priority _malloc _free _event_post _get_free_heap_size _rand
_dport_access_stall_other_cpu_start_wrap _dport_access_stall_other_cpu_end_wrap
_wifi_apb80m_request _wifi_apb80m_release _phy_disable _phy_enable
_phy_common_clock_enable _phy_common_clock_disable _phy_update_country_info
_read_mac _timer_arm _timer_disarm _timer_done _timer_setfn _timer_arm_us
_wifi_reset_mac _wifi_clock_enable _wifi_clock_disable _wifi_rtc_enable_iso
_wifi_rtc_disable_iso _esp_timer_get_time _nvs_set_i8 _nvs_get_i8 _nvs_set_u8
_nvs_get_u8 _nvs_set_u16 _nvs_get_u16 _nvs_open _nvs_close _nvs_commit
_nvs_set_blob _nvs_get_blob _nvs_erase_key _get_random _get_time _random
_slowclk_cal_get _log_write _log_writev _log_timestamp _malloc_internal
_realloc_internal _calloc_internal _zalloc_internal _wifi_malloc _wifi_realloc
_wifi_calloc _wifi_zalloc _wifi_create_queue _wifi_delete_queue _coex_init
_coex_deinit _coex_enable _coex_disable _coex_status_get _coex_condition_set
_coex_wifi_request _coex_wifi_release _coex_wifi_channel_set
_coex_event_duration_get _coex_pti_get _coex_schm_status_bit_clear
_coex_schm_status_bit_set _coex_schm_interval_set _coex_schm_interval_get
_coex_schm_curr_period_get _coex_schm_curr_phase_get _coex_schm_process_restart
_coex_schm_register_cb _coex_register_start_cb _coex_schm_flexible_period_set
_coex_schm_flexible_period_get _coex_schm_get_phase_by_idx _magic""".split()

def load_slots(header):
    import importlib.util, os
    here = os.path.dirname(os.path.abspath(__file__))
    spec = importlib.util.spec_from_file_location("slotsmod", os.path.join(here, "slots.py"))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m.slots(header)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--toolchain", required=True)
    ap.add_argument("--objs", required=True, nargs="+")
    ap.add_argument("--func", default=None)
    ap.add_argument("--json", default=None)
    ap.add_argument("--header", default="esp-idf/components/esp_wifi/include/esp_private/wifi_os_adapter.h")
    ap.add_argument("--who", default=None, help="slots separados por virgula: mostra quem usa")
    a = ap.parse_args()
    od, nm = a.toolchain + "-objdump", a.toolchain + "-nm"
    global SLOTS
    try:
        SLOTS = load_slots(a.header)
    except Exception as e:
        print("aviso: usando lista hardcoded (%s)" % e)

    per_obj = {}
    call_sites = 0
    slot_hits = Counter()
    slot_funcs = defaultdict(set)

    for obj in a.objs:
        if not obj.endswith(".o"):
            continue
        dis = subprocess.run([od, "-dr", obj], capture_output=True, text=True,
                             errors="replace").stdout
        # 1) offsets de literais que contem g_osi_funcs_p
        lit_osi = set()
        for m in re.finditer(r"^\s*([0-9a-f]+):\s+R_XTENSA_32\s+g_osi_funcs_p\s*$", dis, re.M):
            lit_osi.add(int(m.group(1), 16))
        cur = None
        regs = {}       # registrador -> "osi" | "deref"
        n = 0
        fnames = set()
        for line in dis.splitlines():
            mf = re.match(r"^[0-9a-f]+ <([^>]+)>:", line)
            if mf:
                cur = mf.group(1)
                regs = {}
                continue
            m = re.match(r"^\s*([0-9a-f]+):\s+[0-9a-f ]+\s+(\S+)\s*(.*)$", line)
            if not m:
                continue
            _addr, ins, ops = m.group(1), m.group(2), m.group(3)
            am = int(m.group(1), 16)
            if ins.startswith("l32r"):
                # l32r aX, <alvo> ... ; alvo e' o literal
                r = re.match(r"(a\d+),\s*(?:0x)?([0-9a-f]+)", ops)
                if r:
                    tgt = int(r.group(2), 16)
                    regs[r.group(1)] = "osi" if tgt in lit_osi else None
                continue
            lm = re.match(r"(a\d+),\s*(a\d+),\s*(0x[0-9a-f]+|\d+)", ops)
            if lm and ins in ("l32i", "l32i.n"):
                dst, src, off = lm.group(1), lm.group(2), int(lm.group(3), 0)
                if regs.get(src) == "osi" and off == 0:
                    regs[dst] = "deref"
                elif regs.get(src) == "deref" and off % 4 == 0 and 4 <= off <= 4 * len(SLOTS):
                    regs[dst] = ("slot", off // 4)
                    # slot carregado; conta quando for chamado
                else:
                    regs[dst] = None
                continue
            if ins.startswith("mov") and re.match(r"a\d+,\s*a\d+$", ops):
                d, o = [x.strip() for x in ops.split(",")]
                regs[d] = regs.get(o)
                continue
            cm = re.match(r"(a\d+)", ops)
            if ins.startswith("callx") and cm:
                st = regs.get(cm.group(1))
                if isinstance(st, tuple) and st[0] == "slot":
                    call_sites += 1
                    n += 1
                    slot_hits[st[1]] += 1
                    slot_funcs[st[1]].add((os.path.basename(obj), cur))
                # na ABI windowed o chamador perde a10..a15 (janela do chamado)
                for r in ("a10","a11","a12","a13","a14","a15","a0"):
                    regs[r] = None
                continue
            if ins.startswith("call"):
                for r in ("a10","a11","a12","a13","a14","a15","a0"):
                    regs[r] = None
                continue
            # qualquer outra instrucao que escreva no registrador invalida o estado
            wm = re.match(r"(a\d+),", ops)
            if wm:
                regs[wm.group(1)] = None

        if n:
            per_obj[os.path.basename(obj)] = n
            fnames.add(cur)

    print("objetos analisados com uso da vtable: %d" % len(per_obj))
    print("sitios de chamada (callx via slot): %d" % call_sites)
    print("slots distintos usados: %d de %d" % (len(slot_hits), len(SLOTS)))
    print()
    print("%-5s %-32s %6s" % ("slot", "nome", "chamadas"))
    for idx, cnt in slot_hits.most_common():
        name = SLOTS[idx] if idx < len(SLOTS) else ("?%d" % idx)
        print("%-5d %-32s %6d" % (idx, name, cnt))
    print()
    print("-- slots nunca chamados no conjunto --")
    unused = [SLOTS[i] for i in range(len(SLOTS)) if i not in slot_hits]
    print(" ".join(unused) if unused else "(nenhum)")
    if a.who:
        for want in a.who.split(","):
            want = want.strip()
            if want not in SLOTS:
                continue
            i = SLOTS.index(want)
            print("\n-- %s (slot %d): %d chamadas em %d funcoes" % (want, i, slot_hits[i], len(slot_funcs[i])))
            for obj, fn in sorted(slot_funcs[i])[:14]:
                print("     %-28s %s" % (obj, fn))
    if a.json:
        json.dump(dict(call_sites=call_sites,
                       slots={SLOTS[i] if i < len(SLOTS) else str(i): c
                              for i, c in slot_hits.items()},
                       per_obj=per_obj), open(a.json, "w"), indent=1)

if __name__ == "__main__":
    sys.exit(main())
