#!/usr/bin/env python3
"""Generate the time zone files of the root image (rootimg/locale/).

Inferno's Daytime reads /locale/timezone in the classic format:

    STDNAME STDOFF DSTNAME DSTOFF
    start end start end ...

offsets in seconds east of UTC, and each (start, end) pair the daylight
saving interval in seconds since the epoch counted in *standard local*
time (UTC + STDOFF).  The upstream files stop being right in 2019 (Brazil
dropped its summer time, among others), so these are made from the host's
IANA tz database, for the years Daytime can still count (until 2037).

Virgil lists the zones of rootimg/locale/zones ("region|file|label" per
line) and keeps the one picked in /data/timezone as the path of its file;
wmstart binds /data/timezone over /locale/timezone at boot.

Run from the repository root after changing ZONES or when the tz rules
change:  python3 scripts/mkzones.py
"""

import datetime as dt
import os
import sys
from zoneinfo import ZoneInfo

FIRST, LAST = 2024, 2037

# region, IANA name, label shown by Virgil (Latin-1: the panel's fonts)
ZONES = [
    ("Americas", "Pacific/Honolulu", "Honolulu"),
    ("Americas", "America/Anchorage", "Anchorage"),
    ("Americas", "America/Los_Angeles", "Los Angeles, Vancouver"),
    ("Americas", "America/Denver", "Denver"),
    ("Americas", "America/Phoenix", "Phoenix"),
    ("Americas", "America/Mexico_City", "Mexico City"),
    ("Americas", "America/Chicago", "Chicago"),
    ("Americas", "America/Bogota", "Bogotá, Lima, Quito"),
    ("Americas", "America/New_York", "New York, Toronto"),
    ("Americas", "America/Rio_Branco", "Rio Branco (Acre)"),
    ("Americas", "America/Caracas", "Caracas"),
    ("Americas", "America/Manaus", "Manaus, Cuiabá, Porto Velho"),
    ("Americas", "America/Santiago", "Santiago"),
    ("Americas", "America/Halifax", "Halifax"),
    ("Americas", "America/Sao_Paulo", "São Paulo, Brasília, Rio"),
    ("Americas", "America/Argentina/Buenos_Aires", "Buenos Aires"),
    ("Americas", "America/Montevideo", "Montevideo"),
    ("Americas", "America/Noronha", "Fernando de Noronha"),
    ("Europe & Africa", "Atlantic/Azores", "Azores"),
    ("Europe & Africa", "Atlantic/Cape_Verde", "Cabo Verde"),
    ("Europe & Africa", "Europe/London", "London, Dublin"),
    ("Europe & Africa", "Europe/Lisbon", "Lisboa, Porto"),
    ("Europe & Africa", "Europe/Madrid", "Madrid"),
    ("Europe & Africa", "Europe/Paris", "Paris, Brussels"),
    ("Europe & Africa", "Europe/Berlin", "Berlin, Amsterdam"),
    ("Europe & Africa", "Europe/Rome", "Rome"),
    ("Europe & Africa", "Africa/Lagos", "Lagos, Luanda"),
    ("Europe & Africa", "Europe/Athens", "Athens, Bucharest"),
    ("Europe & Africa", "Europe/Kyiv", "Kyiv"),
    ("Europe & Africa", "Africa/Cairo", "Cairo"),
    ("Europe & Africa", "Africa/Johannesburg", "Johannesburg"),
    ("Europe & Africa", "Africa/Maputo", "Maputo"),
    ("Europe & Africa", "Europe/Istanbul", "Istanbul"),
    ("Europe & Africa", "Europe/Moscow", "Moscow"),
    ("Europe & Africa", "Africa/Nairobi", "Nairobi"),
    ("Asia & Oceania", "Asia/Dubai", "Dubai"),
    ("Asia & Oceania", "Asia/Tehran", "Tehran"),
    ("Asia & Oceania", "Asia/Karachi", "Karachi"),
    ("Asia & Oceania", "Asia/Kolkata", "India"),
    ("Asia & Oceania", "Asia/Kathmandu", "Kathmandu"),
    ("Asia & Oceania", "Asia/Dhaka", "Dhaka"),
    ("Asia & Oceania", "Asia/Bangkok", "Bangkok, Hanoi"),
    ("Asia & Oceania", "Asia/Jakarta", "Jakarta"),
    ("Asia & Oceania", "Australia/Perth", "Perth"),
    ("Asia & Oceania", "Asia/Singapore", "Singapore, Kuala Lumpur"),
    ("Asia & Oceania", "Asia/Shanghai", "China, Taipei"),
    ("Asia & Oceania", "Asia/Macau", "Macau, Hong Kong"),
    ("Asia & Oceania", "Asia/Tokyo", "Tokyo"),
    ("Asia & Oceania", "Asia/Seoul", "Seoul"),
    ("Asia & Oceania", "Asia/Dili", "Díli"),
    ("Asia & Oceania", "Australia/Adelaide", "Adelaide"),
    ("Asia & Oceania", "Australia/Brisbane", "Brisbane"),
    ("Asia & Oceania", "Australia/Sydney", "Sydney, Melbourne"),
    ("Asia & Oceania", "Pacific/Auckland", "Auckland"),
    ("UTC", "UTC", "UTC"),
]

UTC = dt.timezone.utc


def fname(tz):
    # the root FS takes names up to 27 bytes: area and city only
    p = tz.split("/")
    return "_".join([p[0], p[-1]] if len(p) > 1 else p)


def offset(z, t):
    """UTC offset (s), DST offset (s) and abbreviation at epoch second t."""
    d = dt.datetime.fromtimestamp(t, UTC).astimezone(z)
    return int(d.utcoffset().total_seconds()), int(d.dst().total_seconds()), d.tzname()


def transitions(z, t0, t1):
    """Epoch seconds where the offset changes in [t0, t1)."""
    out = []
    step = 3600
    t = t0
    prev = offset(z, t)[0]
    while t < t1:
        n = min(t + step, t1)
        cur = offset(z, n)[0]
        if cur != prev:
            lo, hi = t, n          # offset(lo) == prev, offset(hi) == cur
            while hi - lo > 1:
                mid = (lo + hi) // 2
                if offset(z, mid)[0] == prev:
                    lo = mid
                else:
                    hi = mid
            out.append(hi)
            prev = cur
        t = n
    return out


def zonefile(tz):
    z = ZoneInfo(tz)
    t0 = int(dt.datetime(FIRST, 1, 1, tzinfo=UTC).timestamp())
    t1 = int(dt.datetime(LAST + 1, 1, 1, tzinfo=UTC).timestamp())
    std = dst = None
    for y in range(FIRST, LAST + 1):
        for m in (1, 7):
            t = int(dt.datetime(y, m, 1, tzinfo=UTC).timestamp())
            off, d, name = offset(z, t)
            if d == 0 and std is None:
                std = (name, off)
            if d != 0 and dst is None:
                dst = (name, off)
    if std is None:
        sys.exit(f"mkzones: {tz} has no standard time in {FIRST}-{LAST}")
    if dst is None:
        return f"{std[0]} {std[1]} {std[0]} {std[1]}\n"
    stdoff = std[1]
    pairs = []
    start = t0 if offset(z, t0)[1] != 0 else None
    for t in transitions(z, t0, t1):
        if offset(z, t)[1] != 0:
            start = t
        elif start is not None:
            pairs += [start + stdoff, t + stdoff]
            start = None
    if start is not None:
        pairs += [start + stdoff, t1 + stdoff]
    lines = [f"{std[0]} {std[1]} {dst[0]} {dst[1]}"]
    for i in range(0, len(pairs), 6):
        lines.append(" ".join(f"{p:10d}" for p in pairs[i:i + 6]))
    s = "\n".join(lines) + "\n"
    if len(s) > 2048:   # Daytime reads one 2 KB block
        sys.exit(f"mkzones: {tz} is {len(s)} bytes, more than Daytime reads")
    return s


def main():
    root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "rootimg", "locale")
    os.makedirs(root, exist_ok=True)
    keep = {"zones", "timezone"}
    for region, tz, label in ZONES:
        f = fname(tz)
        keep.add(f)
        with open(os.path.join(root, f), "w") as fd:
            fd.write(zonefile(tz))
    for f in os.listdir(root):
        if f not in keep:
            os.remove(os.path.join(root, f))
    with open(os.path.join(root, "zones"), "w", encoding="utf-8") as fd:
        for region, tz, label in ZONES:
            fd.write(f"{region}|{fname(tz)}|{label}\n")
    # the default until Virgil picks one: UTC (wmstart binds
    # /data/timezone over this file once there is one)
    with open(os.path.join(root, "timezone"), "w") as fd:
        fd.write("/locale/UTC\n")
    print(f"mkzones: {len(ZONES)} zones in rootimg/locale")


if __name__ == "__main__":
    main()
