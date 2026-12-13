#!/usr/bin/env python3
"""slots.py -- extrai a ordem exata dos slots de wifi_osi_funcs_t para o S3.

Le o cabecalho do IDF e avalia os #if com os valores do ESP32-S3.  A ordem
e' conferida contra o proprio blob: wifi_osi_funcs_register() le a versao
em [0] e o magic em [0x1dc] => 120 slots de 4 bytes (480 B).

Uso: slots.py [--header FILE] [--index N]
"""
import argparse, re

ENV = dict(CONFIG_IDF_TARGET_ESP32=0, CONFIG_IDF_TARGET_ESP32S2=0,
           CONFIG_ESP_WIFI_TARGET_ESP32=0, CONFIG_IDF_TARGET_ESP32C6=0,
           CONFIG_IDF_TARGET_ESP32C5=0, CONFIG_IDF_TARGET_ESP32C61=0,
           CONFIG_SOC_WIFI_HE_SUPPORT=0, CONFIG_IDF_TARGET_ESP32S3=1)

def ev(expr):
    e = re.sub(r"defined\s*\(\s*(\w+)\s*\)", lambda m: str(int(m.group(1) in ENV)), expr)
    e = re.sub(r"\b[A-Z_][A-Z0-9_]*\b", lambda m: str(ENV.get(m.group(0), 0)), e)
    e = e.replace("&&", " and ").replace("||", " or ")
    e = re.sub(r"!(?!=)", " not ", e)
    try:
        return bool(eval(e))
    except Exception:
        return False

def slots(path):
    h = open(path).read()
    body = h.split("typedef struct wifi_osi_funcs_t {")[1].split("} wifi_osi_funcs_t;")[0]
    out, stack = [], []
    for ln in body.splitlines():
        t = ln.strip()
        if t.startswith("#if"):
            stack.append(ev(t[3:]))
        elif t.startswith("#ifdef"):
            stack.append(t[5:].strip() in ENV)
        elif t.startswith("#else"):
            stack[-1] = not stack[-1]
        elif t.startswith("#endif"):
            stack.pop()
        elif all(stack):
            if t.endswith(";") or t.endswith(")"):
                m = re.search(r"(?<![\w])(_\w+)", t)
                if m:
                    out.append(m.group(1))
    return out

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--header", default="esp-idf/components/esp_wifi/include/esp_private/wifi_os_adapter.h")
    ap.add_argument("--index", type=int, default=None)
    a = ap.parse_args()
    s = slots(a.header)
    if a.index is not None:
        print(s[a.index]); return
    print("# %d slots, %d bytes, magic no slot %d (offset 0x%x)" %
          (len(s), 4 * len(s), len(s) - 1, 4 * (len(s) - 1)))
    for i, n in enumerate(s):
        print("%3d 0x%03x %s" % (i, 4 * i, n))

if __name__ == "__main__":
    main()
