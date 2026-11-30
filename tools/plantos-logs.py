#!/usr/bin/env python3
"""Compact PlantOS device-log search (Loki on kelso, queried over SSH).

The device log (MQTT plantos/debug) lands in Loki on kelso (127.0.0.1:3100, labels job="plantos",
level, component, source). This script runs the query there via `ssh kelso curl ...` and prints one
short line per event, with identical consecutive messages collapsed ("x123").

Examples:
  tools/plantos-logs.py                              # alert,state,boot,error of the last 12 h
  tools/plantos-logs.py -s 3d -t alert               # alerts of the last 3 days
  tools/plantos-logs.py --from "29.11 22:00" --to "30.11 02:00" -t state,night
  tools/plantos-logs.py -s 24h -t ph -g "dose|correction"
  tools/plantos-logs.py -s 7d -t warn --count        # histogram of warning/error texts
  tools/plantos-logs.py -s 1h -t all -c actuator.safety
  tools/plantos-logs.py --types                      # list event types
"""
import argparse, datetime as dt, json, re, subprocess, sys
from collections import Counter
from zoneinfo import ZoneInfo

TZ = ZoneInfo("Europe/Berlin")
LOKI = "http://127.0.0.1:3100/loki/api/v1/query_range"
PAGE = 5000

# type -> (extra stream selector, LogQL line regex or None)
TYPES = {
    "alert":    ("", r"ALERT: |\[RESOLVED\]|Alerts \("),
    "state":    ("", r"State [A-Z_]+ -> |State transition:|Resume from|Returning to IDLE"),
    "boot":     ("", r"ESPHome version|setup\(\) finished|Rebooting|Update complete|System rebooted|Boot seems|boot loop"),
    "error":    (', level="error"', None),
    "warn":     (', level=~"warn|error"', None),
    "ph":       ("", r"pH |Acid|acid|PH_"),
    "ec":       ("", r"EC |Feed|feed|Nutrient|FEEDING"),
    "water":    ("", r"[Ff]ill|[Dd]rain|[Ee]mpty|WaterValve|Wastewater|[Rr]eservoir|level"),
    "safety":   ("", r"REJECTED|VIOLATION|[Ee]mergency|BLOCKED|[Bb]locked|shutoff|PLAUSIBILITY"),
    "actuator": (', component="actuator.safety"', None),
    "net":      ("", r"MQTT|WiFi|[Ww]ifi|Shelly|sntp|[Dd]isconnect"),
    "night":    ("", r"[Nn]ight"),
    "preset":   ("", r"Preset|[Cc]alendar|grow day|Day \d"),
    "status":   ("", r"=== PlantOS status|^\[.\]\[plantos_controller:\d+\]: (K:|Hardware:|Calendar:|Actuators:|Sensors:|PSM:|State:)"),
    "all":      ("", None),
}
DEFAULT_TYPES = "alert,state,boot,error"
LEVELS = {"error": "E", "warn": "W", "info": "I", "config": "C", "debug": "D", "trace": "V"}
PREFIX = re.compile(r"^\[(\w)\]\[([\w.\-]+):\d+\]: ?")


def parse_time(s, now):
    """'12h', '3d', '90m' (ago), '22:00' (today), '29.11 22:00', '2026-11-29 22:00', ISO."""
    m = re.fullmatch(r"(\d+)([smhdw])", s)
    if m:
        mult = {"s": 1, "m": 60, "h": 3600, "d": 86400, "w": 604800}[m[2]]
        return now - dt.timedelta(seconds=int(m[1]) * mult)
    if s == "now":
        return now
    m = re.fullmatch(r"(\d{1,2}):(\d{2})", s)
    if m:
        return now.replace(hour=int(m[1]), minute=int(m[2]), second=0, microsecond=0)
    m = re.fullmatch(r"(\d{1,2})\.(\d{1,2})\.?(\d{4})?(?:[ T](\d{1,2}):(\d{2}))?", s)
    if m:
        return dt.datetime(int(m[3] or now.year), int(m[2]), int(m[1]), int(m[4] or 0), int(m[5] or 0), tzinfo=TZ)
    t = dt.datetime.fromisoformat(s)
    return t if t.tzinfo else t.replace(tzinfo=TZ)


def loki(query, start_ns, end_ns, limit):
    """Fetch up to `limit` lines oldest-first, paging forward."""
    out = []
    while len(out) < limit:
        n = min(PAGE, limit - len(out))
        # the query goes in on stdin (query@-): no remote shell quoting of LogQL
        cmd = (f"curl -sG {LOKI} --data-urlencode query@- --data-urlencode start={start_ns} "
               f"--data-urlencode end={end_ns} --data-urlencode limit={n} --data-urlencode direction=forward")
        r = subprocess.run(["ssh", "-C", "-o", "ConnectTimeout=10", "kelso", cmd], input=query,
                           capture_output=True, text=True)
        if r.returncode or not r.stdout.startswith("{"):
            sys.exit(f"loki query failed ({r.returncode}): {r.stderr.strip() or r.stdout[:300]}")
        page = []
        for st in json.loads(r.stdout)["data"]["result"]:
            page += [(int(ts), line) for ts, line in st["values"]]
        page.sort()
        out += page
        if len(page) < n:
            break
        start_ns = page[-1][0] + 1
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-s", "--since", default="12h", help="start, relative (12h, 3d) or absolute (default 12h)")
    ap.add_argument("--from", dest="frm", help="absolute start (overrides --since): '29.11 22:00', ISO, 'HH:MM'")
    ap.add_argument("--to", default="now", help="end (same formats, default now)")
    ap.add_argument("-t", "--type", default=DEFAULT_TYPES, help=f"comma list of event types (default {DEFAULT_TYPES})")
    ap.add_argument("-g", "--grep", help="extra regex (RE2) the line must match")
    ap.add_argument("-v", "--exclude", help="regex (RE2) of lines to drop")
    ap.add_argument("-c", "--component", help="ESPHome log tag, e.g. plantos_controller, actuator.safety")
    ap.add_argument("-n", "--max", type=int, default=200, help="max printed lines after collapsing (default 200)")
    ap.add_argument("--fetch", type=int, default=20000, help="max lines fetched per type (default 20000)")
    ap.add_argument("--count", action="store_true", help="histogram of message texts (numbers -> #) instead of lines")
    ap.add_argument("--source", choices=["live", "archive"], help="Loki source label (default both)")
    ap.add_argument("--types", action="store_true", help="list event types and exit")
    a = ap.parse_args()

    if a.types:
        for k, (sel, rx) in TYPES.items():
            print(f"{k:9} {sel.strip(', ') or ''} {rx or ''}".rstrip())
        return

    now = dt.datetime.now(TZ)
    start = parse_time(a.frm or a.since, now)
    end = parse_time(a.to, now)
    s_ns, e_ns = int(start.timestamp() * 1e9), int(end.timestamp() * 1e9)

    types = [t.strip() for t in a.type.split(",") if t.strip()]
    bad = [t for t in types if t not in TYPES]
    if bad:
        sys.exit(f"unknown type(s) {bad}; known: {', '.join(TYPES)}")

    base = 'job="plantos"'
    if a.component:
        base += f', component="{a.component}"'
    if a.source:
        base += f', source="{a.source}"'

    lines = {}
    for t in types:
        sel, rx = TYPES[t]
        q = "{" + base + sel + "}"
        if rx:
            q += f" |~ `{rx}`"
        if a.grep:
            q += f" |~ `{a.grep}`"
        if a.exclude:
            q += f" !~ `{a.exclude}`"
        for ts, line in loki(q, s_ns, e_ns, a.fetch):
            lines[(ts, line)] = None  # dedupe across types / live+archive overlap
    rows = sorted(lines)

    hdr = f"# {start:%d.%m %H:%M} - {end:%d.%m %H:%M} | {','.join(types)}" + (f" | grep {a.grep}" if a.grep else "")
    print(f"{hdr} | {len(rows)} lines")

    if a.count:
        c = Counter()
        for _, line in rows:
            m = PREFIX.match(line)
            key = (f"{m[1]} {m[2]}: " if m else "") + line[m.end() if m else 0:]
            c[re.sub(r"\d+(\.\d+)?", "#", key)] += 1
        for k, n in c.most_common(a.max):
            print(f"{n:6} {k[:200]}")
        return

    out, prev, run = [], None, []
    def flush():
        if not run:
            return
        t0 = run[0][0]
        s = f"{t0:%d.%m %H:%M:%S} {prev}"
        if len(run) > 1:
            s += f"  x{len(run)} until {run[-1][0]:%d.%m %H:%M}"
        out.append(s)
    for ts, line in rows:
        m = PREFIX.match(line)
        msg = (f"{m[1]} {m[2]}: " if m else "") + line[m.end() if m else 0:]
        msg = msg[:240]
        if msg != prev:
            flush()
            prev, run = msg, []
        run.append((dt.datetime.fromtimestamp(ts / 1e9, TZ), msg))
    flush()
    if len(out) > a.max:
        print(f"# showing last {a.max} of {len(out)} (use -n or narrow the range)")
        out = out[-a.max:]
    print("\n".join(out))


if __name__ == "__main__":
    main()
