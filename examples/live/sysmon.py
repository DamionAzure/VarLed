#!/usr/bin/env python3
"""VarLed live demo: a real-time system monitor built from two independent processes.

    python sysmon.py publish [--key SECRET] [--hz 10]     # terminal 1: publishes this machine's CPU / memory
    python sysmon.py watch   [--key SECRET]               # terminal 2 (and 3, 4 ...): live dashboard

No server, no sockets, no daemon: the publisher writes numbers into a shared-memory region and every
dashboard reads them straight out of it. Start the dashboard first or second, stop and restart either side:
it keeps working. Kill the publisher and the dashboards flag it as STALE.
Needs only Python 3 and the built VarLed library (set VARLED_LIB if it is not found automatically)."""
import argparse, os, socket, sys, time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "python"))
import varled
from varled import VarLed, VarLedError, I64, F64, STRING

REGION = "sysmon"
VARS = [("tick", I64), ("cpu_percent", F64), ("mem_percent", F64), ("mem_used_mb", I64),
        ("mem_total_mb", I64), ("uptime_s", I64), ("host", STRING)]


# ---------------------------------------------------------------- real machine stats (stdlib only)
class Stats:
    def __init__(self):
        self.win = os.name == "nt"
        self.prev = self._cpu_times()
        self.t0 = time.time()

    def _cpu_times(self):                                   # (busy, total)
        if self.win:
            import ctypes
            class FT(ctypes.Structure): _fields_ = [("lo", ctypes.c_ulong), ("hi", ctypes.c_ulong)]
            i, k, u = FT(), FT(), FT()
            ctypes.windll.kernel32.GetSystemTimes(ctypes.byref(i), ctypes.byref(k), ctypes.byref(u))
            v = lambda f: (f.hi << 32) | f.lo
            total = v(k) + v(u)                             # kernel time already includes idle time
            return total - v(i), total
        try:
            f = open("/proc/stat").readline().split()[1:]
            vals = [int(x) for x in f]
            idle = vals[3] + (vals[4] if len(vals) > 4 else 0)
            return sum(vals) - idle, sum(vals)
        except OSError:
            return 0, 0

    def cpu_percent(self):
        busy, total = self._cpu_times()
        pb, pt = self.prev
        self.prev = (busy, total)
        return 100.0 * (busy - pb) / (total - pt) if total > pt else 0.0

    def memory(self):                                       # (used_mb, total_mb)
        if self.win:
            import ctypes
            class MS(ctypes.Structure):
                _fields_ = [("len", ctypes.c_ulong), ("load", ctypes.c_ulong)] + \
                           [(n, ctypes.c_ulonglong) for n in ("tot", "avail", "totpf", "availpf", "totv", "availv", "availx")]
            m = MS(); m.len = ctypes.sizeof(MS)
            ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(m))
            return (m.tot - m.avail) // 2**20, m.tot // 2**20
        try:
            kv = {l.split(":")[0]: int(l.split()[1]) for l in open("/proc/meminfo")}
            return (kv["MemTotal"] - kv["MemAvailable"]) // 1024, kv["MemTotal"] // 1024
        except (OSError, KeyError):
            return 0, 0


# ---------------------------------------------------------------- publisher
def publish(key, hz):
    v = VarLed.create_or_attach(REGION, key=key)            # re-runnable: attaches to a leftover region
    v.set_idle_timeout(15000)                               # region frees itself 15 s after everyone is gone (POSIX)
    a = {n: v.register(n, t) for n, t in VARS}
    st = Stats(); v.set(a["host"], socket.gethostname())
    print(f"publishing to region '{REGION}'{' (keyed)' if key else ''} at {hz} Hz. Ctrl+C to stop.")
    tick, period, nxt = 0, 1.0 / hz, time.time()
    try:
        while True:
            time.sleep(max(0.0, nxt - time.time())); nxt += period
            used, total = st.memory()
            v.set(a["cpu_percent"], st.cpu_percent())
            v.set(a["mem_used_mb"], used); v.set(a["mem_total_mb"], total)
            v.set(a["mem_percent"], 100.0 * used / total if total else 0.0)
            v.set(a["uptime_s"], int(time.time() - st.t0))
            tick += 1; v.set(a["tick"], tick)               # written last: "all the numbers above are fresh"
            if tick % hz == 0: print(f"\r tick {tick}  cpu {v.get(a['cpu_percent']):5.1f}%  mem {v.get(a['mem_percent']):5.1f}%", end="", flush=True)
    except KeyboardInterrupt:
        print("\nstopped.")
    finally:
        v.close()


# ---------------------------------------------------------------- dashboard
BLOCKS = "▁▂▃▄▅▆▇█"
def bar(pct, w=30): n = int(round(max(0, min(100, pct)) / 100 * w)); return "█" * n + "░" * (w - n)
def spark(h): return "".join(BLOCKS[min(7, int(x / 100 * 8))] for x in h)

def watch(key):
    if hasattr(sys.stdout, "reconfigure"): sys.stdout.reconfigure(encoding="utf-8")
    tty = sys.stdout.isatty()
    if tty and os.name == "nt": os.system("")               # enable ANSI escapes in the Windows console
    v, waited = None, False
    while v is None:
        try: v = VarLed.attach(REGION, key=key)
        except varled.VarLedAbiError as e: sys.exit(f"library/region mismatch: {e}")
        except VarLedError as e:
            c = getattr(e, "code", None)
            if c == -12: sys.exit("wrong or missing access key (VL_ERR_KEY): pass the same --key the publisher used")
            if c in (-2, -3) or c is None:
                if not waited: print(f"waiting for a publisher on '{REGION}' (run: python sysmon.py publish) ..."); waited = True
                time.sleep(0.5)
            else: sys.exit(f"cannot attach: VarLed error {c}")
    a = {n: v.register(n, t) for n, t in VARS}
    cpu_h, mem_h, seen, last_tick, last_change = [], [], [], None, time.time()
    reads, t_rate, rate = 0, time.time(), 0.0
    if tty: print("\x1b[2J", end="")
    try:
        while True:
            now = time.time()
            tick = v.get(a["tick"]); reads += 1
            if tick != last_tick:
                last_tick, last_change = tick, now; seen.append(now)
                cpu_h.append(v.get(a["cpu_percent"])); mem_h.append(v.get(a["mem_percent"]))
                del cpu_h[:-40], mem_h[:-40]
            seen = [t for t in seen if now - t < 2.0]
            if now - t_rate >= 1.0: rate, reads, t_rate = reads / (now - t_rate), 0, now
            stale = now - last_change > 1.5
            cpu, mem = v.get(a["cpu_percent"]), v.get(a["mem_percent"])
            up = v.get(a["uptime_s"]); used, tot = v.get(a["mem_used_mb"]), v.get(a["mem_total_mb"])
            state = "STALE: publisher stopped?" if stale else f"LIVE  {len(seen) / 2.0:4.1f} updates/s seen"
            lines = [f" VarLed live monitor   region '{REGION}'   host {v.get(a['host'])}",
                     f" publisher: {state}   (tick {tick})   this reader polls {rate:,.0f} reads/s", "",
                     f" CPU  {bar(cpu)} {cpu:5.1f}%  {spark(cpu_h)}",
                     f" MEM  {bar(mem)} {mem:5.1f}%  {spark(mem_h)}   {used / 1024:.1f} / {tot / 1024:.1f} GB", "",
                     f" up {up // 3600}h {up % 3600 // 60:02d}m {up % 60:02d}s since publisher start     Ctrl+C to quit"]
            if tty: print("\x1b[H" + "\n".join(l.ljust(100) for l in lines), end="", flush=True)
            elif int(now) != int(now - 0.06): print(" | ".join(l.strip() for l in lines if l.strip()), flush=True)
            time.sleep(0.05)
    except KeyboardInterrupt:
        pass
    finally:
        v.close()


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("mode", choices=["publish", "watch"])
    ap.add_argument("--key", help="optional access key (publisher and dashboards must agree)")
    ap.add_argument("--hz", type=int, default=10, help="publisher update rate (default 10)")
    a = ap.parse_args()
    try: publish(a.key, max(1, a.hz)) if a.mode == "publish" else watch(a.key)
    except VarLedError as e: sys.exit(f"VarLed error {getattr(e, 'code', e)}")
