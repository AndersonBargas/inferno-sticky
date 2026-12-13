#!/usr/bin/env python3
"""Console do ESP32-S3 (UART0 ou USB-Serial/JTAG), interativo.

    ./scripts/console.py                 # 115200 8N1, sem reset
    ./scripts/console.py --reset         # pulsa RTS para resetar a placa
    ./scripts/console.py -t 20           # sai depois de 20 s

Mostra o que chega e manda o stdin para a placa (digite `echo ok` e Enter).
Como o kernel escreve o console tambem no USB-Serial/JTAG (uart.c), o
mesmo texto aparece na porta USB nativa quando ela esta' conectada.

Se o macOS negar a abertura da porta, rode fora do sandbox do agente.
"""

import argparse
import os
import select
import sys
import time

import serial


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-p", "--port", default="/dev/cu.usbmodem5CBC4437941",
                    help="porta serial (default: %(default)s)")
    ap.add_argument("-b", "--baud", type=int, default=115200)
    ap.add_argument("-t", "--seconds", type=float, default=0,
                    help="0 = fica para sempre")
    ap.add_argument("--reset", action="store_true",
                    help="pulsa RTS para resetar a placa")
    a = ap.parse_args()

    ser = serial.Serial(a.port, a.baud, timeout=0.05, write_timeout=1)
    ser.dtr = False
    if a.reset:
        ser.rts = True
        time.sleep(0.12)
        ser.rts = False
        time.sleep(0.05)

    t0 = time.time()
    stdin_open = True
    header = True
    try:
        while True:
            if a.seconds and time.time() - t0 > a.seconds:
                break
            fds = [ser]
            if stdin_open:
                fds.append(sys.stdin.buffer)
            r, _, _ = select.select(fds, [], [], 0.1)
            if ser in r:
                data = ser.read(4096)
                if data:
                    if header:
                        print("\n--- %s @ %d ---" % (a.port, a.baud))
                        header = False
                    sys.stdout.buffer.write(data)
                    sys.stdout.buffer.flush()
            if stdin_open and sys.stdin.buffer in r:
                line = sys.stdin.buffer.readline()
                if not line:
                    stdin_open = False
                else:
                    ser.write(line)
                    ser.flush()
    except KeyboardInterrupt:
        pass
    finally:
        ser.close()


if __name__ == "__main__":
    sys.exit(main())
