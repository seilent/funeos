import glob
import os
import re
import sys

HZ = 100
SPIKE_MS = 16.0

frame_line = re.compile(r"funeos: frames ([a-z0-9-]+)( run \d+)?: (\d+) frames, ([\d.]+) fps, (\d+) late(.*)")
run_line = re.compile(r"funeos: frames ([a-z0-9-]+) run (\d+):")
work_part = re.compile(r"\bwork avg ([\d.]+) p50 ([\d.]+) p95 ([\d.]+)")
prof_line = re.compile(r"funeos: prof-frame ([a-z0-9-]+) (\d+): (.*)")
win_prof = re.compile(r"funeos: prof ([a-z0-9-]+): .*, cpu ([\d.]+)/[\d.]+/[\d.]+")
cpuf_part = re.compile(r"\bcpuf (\d+) \(cap (\d+), paint (\d+), slot (\d+), lost (\d+), path (\d+)\)")
path_part = re.compile(r"\bdirect (\d+), pool (\d+)(?:, page (\d+))?")
class_part = re.compile(r"\bnoform (\d+), moved (\d+), down (\d+), failed (\d+)(?: \(([^)]*)\))?")


def gl_cols(rest):
    c, p, k = cpuf_part.search(rest), path_part.search(rest), class_part.search(rest)
    why = []
    if c:
        why += [f"{n}:{v}" for n, v in zip(("cap", "paint", "slot", "lost", "path"), c.groups()[1:]) if v != "0"]
    if p:
        why += [f"{n}:{v}" for n, v in zip(("direct", "pool", "page"), p.groups()) if v and v != "0"]
    cols = [c.group(1) if c else "-", ",".join(why) or "-"]
    if k:
        fails = ",".join(x.replace(" ", ":") for x in (k.group(5) or "").split(", ") if x)
        cols += [k.group(1), k.group(2), k.group(3), k.group(4), fails or "-"]
    else:
        cols += ["-"] * 5
    return " ".join(cols)


def snap(path):
    out = {"tis": {}, "cur": {}, "rel": {}, "trans": {}, "temp": {}, "cool": {}, "stat": {}, "tasks": {}, "status": {}}
    if not os.path.exists(path):
        return None
    sec = None
    for raw in open(path, errors="replace"):
        ln = raw.rstrip("\n")
        if ln.startswith("== "):
            sec = ln[3:].split()
            if sec[0] == "uptime":
                out["uptime"] = float(sec[1])
            continue
        if not sec:
            continue
        head = sec[0]
        kind = sec[1] if len(sec) > 1 else ""
        if head.startswith("cpu") and kind == "tis":
            f, t = ln.split()[:2]
            out["tis"].setdefault(head, {})[int(f)] = int(t)
        elif head.startswith("cpu") and kind == "cur":
            out["cur"][head] = int(ln.split()[0])
        elif head.startswith("cpu") and kind == "rel":
            out["rel"][head] = ln.split()[0] if ln.split() else head[3:]
        elif head.startswith("cpu") and kind == "trans":
            out["trans"][head] = int(ln.split()[0])
        elif head.startswith("thermal_zone"):
            out["temp"][head] = int(ln.split()[0])
        elif head.startswith("cooling_device"):
            out["cool"][head] = ln.split()[0]
        elif head == "stat":
            p = ln.split()
            out["stat"][p[0]] = [int(x) for x in p[1:]]
        elif head in ("tasks", "gltasks"):
            close = ln.rfind(")")
            tid = ln[: ln.find(" ")]
            comm = ln[ln.find("(") + 1 : close]
            f = ln[close + 2 :].split()
            prefix = "gl:" if head == "gltasks" else ""
            out["tasks"][prefix + tid] = (prefix + comm, int(f[11]) + int(f[12]), head == "tasks" and tid == kind)
        elif head == "status":
            k, v = ln.split(":", 1)
            out["status"][k] = v.strip()
    return out


def busy(a, b):
    x, y = a["stat"].get("cpu"), b["stat"].get("cpu")
    if not x or not y:
        return None
    d = [j - i for i, j in zip(x, y)]
    tot = sum(d)
    return 100.0 * (tot - d[3] - (d[4] if len(d) > 4 else 0)) / tot if tot else None


def threads(a, b, wall):
    rows = []
    ui = 0.0
    gl_seen = any(k.startswith("gl:") for k in a["tasks"])
    for tid, (comm, t, main) in b["tasks"].items():
        if tid.startswith("gl:") and not gl_seen:
            continue
        prev = a["tasks"].get(tid)
        born = not prev or prev[0] != comm or prev[1] > t
        if main and born:
            ui = None
            continue
        d = t if born else t - prev[1]
        share = 100.0 * d / (wall * HZ) if wall > 0 else 0.0
        if main:
            ui = share
        else:
            rows.append((share, comm))
    rows.sort(reverse=True)
    other = rows[0] if rows else (0.0, "-")
    return ui, other


def share(v):
    return "-" if v is None else f"{v:.1f}"


def policies(s):
    seen, out = set(), []
    for c in sorted(s["tis"], key=lambda c: int(c[3:])):
        key = s["rel"].get(c, c[3:])
        if key not in seen:
            seen.add(key)
            out.append(c)
    return out


def residency(a, b):
    res, trans, clock = [], [], []
    for c in policies(b):
        x, y = a["tis"].get(c, {}), b["tis"][c]
        parts = []
        for f in sorted(y):
            d = (y[f] - x.get(f, y[f])) * 10
            if d > 0:
                parts.append(f"{f // 1000}:{d}")
        res.append(f"{c}=" + (",".join(parts) or "-"))
        t = b["trans"].get(c, 0) - a["trans"].get(c, 0)
        trans.append(f"{c}=" + (str(t) if t >= 0 else "-"))
        clock.append(f"{c}={a['cur'].get(c, 0) // 1000}")
    return ";".join(res) or "-", ";".join(trans) or "-", ";".join(clock) or "-"


def temps(b):
    return "/".join(str(b["temp"][z] // 1000) for z in sorted(b["temp"])) or "-"


def prof(path):
    rows, cpu50 = [], {}
    if not os.path.exists(path):
        return rows, cpu50
    for ln in open(path, errors="replace"):
        w = win_prof.search(ln)
        if w:
            cpu50[w.group(1)] = float(w.group(2))
            continue
        m = prof_line.search(ln)
        if not m:
            continue
        kv = m.group(3).split()
        vals = {kv[i]: kv[i + 1] for i in range(0, len(kv) - 1, 2)}
        rows.append((m.group(1), m.group(2), float(vals.get("work", 0)), float(vals.get("cpu", 0)), m.group(3)))
    return rows, cpu50


def step_no(path):
    head = os.path.basename(path).split("-", 1)[0]
    return int(head) if head.isdigit() else 1 << 30


def main(run):
    steps = sorted(glob.glob(os.path.join(run, "*.frames")), key=step_no)
    table, spikes, idle = [], [], []
    prev = prevf = None
    for fr in steps:
        base = fr[: -len(".frames")]
        label = os.path.basename(base)
        cur, start, after = snap(base + ".cpu"), snap(base + ".idle0"), snap(base + ".idle")
        start = start or cur
        if start and after:
            iw = after["uptime"] - start["uptime"]
            iui, iother = threads(start, after, iw)
            ib = busy(start, after)
            idle.append(f"{label} {iw:.2f} {ib:.1f} {share(iui)} {iother[1]} {iother[0]:.1f}" if ib is not None else f"{label} {iw:.2f} - - - -")
        if not (prev and cur):
            prev, prevf = after or cur, cur
            continue
        wall = cur["uptime"] - prev["uptime"]
        res, trans, clock = residency(prevf or prev, cur)
        ui, other = threads(prev, cur, wall)
        p, cpu50 = prof(base + ".prof")
        work50, rows = {}, []
        for ln in open(fr, errors="replace"):
            m = frame_line.search(ln)
            if m and not m.group(2):
                rows.append(m)
                w = work_part.search(m.group(6))
                if w:
                    work50[m.group(1)] = float(w.group(2))
        hot = {}
        for fam, n, w, c, rest in p:
            mw, mc = work50.get(fam, 0.0), cpu50.get(fam, 0.0)
            if (mw and w > 2 * mw) or (mc and c > 2 * mc) or w > SPIKE_MS or c > SPIKE_MS:
                hot[fam] = hot.get(fam, 0) + 1
                spikes.append(f"{label} {fam} {n} work {w} p50 {mw} cpu {c} p50 {mc} res {res} other {other[1]} {other[0]:.1f} | {rest}")
        runs = {}
        for ln in open(fr, errors="replace"):
            m = run_line.search(ln)
            if m:
                runs[m.group(1)] = max(runs.get(m.group(1), 0), int(m.group(2)))
        for m in rows:
            fam, nfr, fps, late = m.group(1), int(m.group(3)), m.group(4), int(m.group(5))
            w = work_part.search(m.group(6))
            lp = 100.0 * late / nfr if nfr else 0.0
            table.append(f"{label} {fam} {runs.get(fam, 0)} {fps} {lp:.1f} {w.group(1) if w else '-'} {w.group(2) if w else '-'} {w.group(3) if w else '-'} "
                         f"{hot.get(fam, 0)} {res} {trans} {clock} {temps(cur)} {share(ui)} {other[1]} {other[0]:.1f} "
                         f"{gl_cols(m.group(6))}")
        prev, prevf = after or cur, cur
    print("label family runs fps late_pct work_avg work_p50 work_p95 spikes residency_mhz_ms transitions start_clock_mhz temp_c ui_share top_other top_other_share "
          "cpuf cpuf_why noform moved down failed failed_why")
    for r in table:
        print(r)
    print("spike label family frame work p50 cpu p50 residency other | sections (prof-frame lines exist only for frames over 16.3 ms of work and events)")
    for r in spikes:
        print("spike " + r)
    print("idle label wall_s busy_pct ui_share top_other top_other_share")
    for r in idle:
        print("idle " + r)


if __name__ == "__main__":
    main(sys.argv[1])
