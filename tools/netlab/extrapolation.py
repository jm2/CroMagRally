#!/usr/bin/env python3
"""What client visual extrapolation does to the picture, from a paired netlab series.

Needs the network test bed (#55: netlab.py, paired.py) and a lab build of this branch merged
with it. In Main.c the merge keeps NetLab_SkipRaceDraw() between NetSmooth_BeginDraw() and
NetSmooth_EndDraw(). Then apply extrapolation-lab.patch, a lab-only hook that #55's NetLab_Cars
needs. -DCMR_NETLAB=ON then traces P lines (on clients, every car's true position after each
step, with the step's length in ticks) and, from NetSmooth.c, X lines (every car as drawn on
each race frame, `lead` ticks ahead of the simulation, or behind if negative). A frame's
display time is the simulation time it shows plus its lead.

  visible freeze  a frame whose display time didn't advance; it counts the time since the frame
                  before it, as netlab.py's hold_ms does
  guess error     |drawn - truth at the display time|, on frames drawn ahead (lead > 0)
  behind error    the same on frames drawn behind (lead < 0): positions the simulation already
                  had, so near zero (the last step is a straight line, the path isn't quite)
  glitch          |drawn - where smooth playback would have it|: the truth at the previous
                  frame's display time plus one tick. A freeze costs a frame of the car's
                  motion, a catch-up of k steps k - 1 frames, a wrong guess what it missed by.
  lag             (host frames kept in hand - lead) x 16.7 ms: how far the picture runs
                  behind the newest host frame the client has

Error and glitches count only cars on the move (5 to 200 units a tick; more is a respawn).

usage:
  extrapolation.py OUT --pair ext/res [--pair ...] [--with LABEL=OTHER_OUT ...] [--by-scenario]

  A series run with one build as two arms (the second with env=CMR_EXTRAPOLATE:0):
    paired.py run OUT --arm ext=BUILD --arm res=BUILD,env=CMR_EXTRAPOLATE:0 --reps 5 --seed 2027
  --with loads another series' arms as LABEL.ARM, for pairs across series that share their
  timings (same --seed, --reps and --scenarios): --pair ext/old.ext."""
import argparse
import bisect
import math
import statistics
import sys
from collections import defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from paired import diff_stat, paired_boot, ratio_stat, runs  # noqa: E402

FRAME_MS = 1000 / 60
MOVING, TELEPORT = 5.0, 200.0		# units a tick
WHEELBASE = 170.0					# units, front to rear axle (Player_Car.c wheelOffsets: 159-183)
LINKS = ("lan", "wifi", "badwifi", "vpn")


def parse(trace):
    """me, truth per sim frame, each frame's step ticks and sim time, frames, X lines (with the
    time of the frame that drew them), F lines."""
    lines = trace.read_text().splitlines()
    start = max(i for i, l in enumerate(lines) if l.startswith("R "))
    me = int(dict(kv.split("=", 1) for kv in lines[start].split()[2:] if "=" in kv)["me"])
    truth, ticks, drawn, frames, last_x = {}, {}, [], [], None
    for line in lines[start:]:
        p = line.split()
        if p[0] == "P":
            v = list(map(float, p[4:]))
            truth[int(p[2])] = [tuple(v[i:i + 3]) for i in range(0, len(v), 3)]
            ticks[int(p[2])] = float(p[3])
        elif p[0] == "X":
            v = list(map(float, p[4:]))
            drawn.append([int(p[2]), float(p[3]), [tuple(v[i:i + 3]) for i in range(0, len(v), 3)], None])
            last_x = (int(p[2]), float(p[3]))
        elif p[0] == "F" and len(p) > 6:			# time, sim, steps, kept in hand, held; and the lead drawn
            sim = int(p[2])
            drew = last_x and last_x[0] == sim
            if drew:
                drawn[-1][3] = int(p[1])
            frames.append((sim, int(p[3]), int(p[5]), int(p[6]), last_x[1] if drew else 0.0))
            last_x = None
    order = sorted(truth)
    stime, t = {}, 0.0
    for f in order:
        t += ticks[f]
        stime[f] = t
    return me, truth, ticks, stime, order, drawn, frames


class Timeline:
    def __init__(self, truth, stime, order):
        self.truth, self.order, self.times = truth, order, [stime[f] for f in order]

    def at(self, t):
        """Every car's position at simulation time t (ticks), or None outside the race."""
        k = bisect.bisect_right(self.times, t + 1e-6) - 1
        if k < 0:
            return None
        if abs(self.times[k] - t) < 1e-4:
            return self.truth[self.order[k]]
        if k + 1 >= len(self.order):
            return None
        a, b = self.truth[self.order[k]], self.truth[self.order[k + 1]]
        f = (t - self.times[k]) / (self.times[k + 1] - self.times[k])
        return [tuple(x + (y - x) * f for x, y in zip(pa, pb)) for pa, pb in zip(a, b)]


def live(p):
    return any(abs(x) > 1e-3 for x in p)


def analyze(trace):
    me, truth, ticks, stime, order, drawn, frames = parse(trace)
    if len(order) < 2 or not drawn:
        return None
    tl = Timeline(truth, stime, order)
    first, last = order[0], order[-1]
    out = dict(n=0, freeze_ns=0, ahead=0, behind=0, err=[], behind_err=[], glitch=[], speed=[])
    prev = prev_when = None
    for sim, lead, pos, when in (d for d in drawn if first < d[0] <= last):
        t = stime[sim] + lead
        out["n"] += 1
        out["ahead"] += lead > 1e-6
        out["behind"] += lead < -1e-6
        if prev is not None:
            if t - prev <= 1e-3 and when is not None and prev_when is not None:
                out["freeze_ns"] += when - prev_when
            ideal, base = tl.at(prev + 1), tl.at(prev)
            if ideal and base:
                for d, q, b in zip(pos, ideal, base):
                    v = math.dist(b, q)
                    if live(d) and live(q) and MOVING <= v <= TELEPORT:
                        out["glitch"].append(math.dist(d, q) / v)		# in frames of that car's motion
                        out["speed"].append(v)
        if abs(lead) > 1e-6 and sim - 1 in truth:
            tr = tl.at(t)
            if tr:
                for i, (d, q) in enumerate(zip(pos, tr)):
                    v = math.dist(truth[sim][i], truth[sim - 1][i]) / ticks[sim]
                    if MOVING <= v <= TELEPORT and live(d) and live(q):
                        out["err" if lead > 0 else "behind_err"].append(math.dist(d, q))
        prev, prev_when = t, when
    racing = [f for f in frames if f[0] > first]
    n = max(out["n"], 1)
    return dict(freeze_ms=out["freeze_ns"] / 1e6, ahead=out["ahead"] / n, behind=out["behind"] / n,
                err=out["err"], behind_err=out["behind_err"], glitch=out["glitch"], speed=out["speed"],
                big_glitch=sum(g > 1 for g in out["glitch"]) / max(len(out["glitch"]), 1),
                lag_ms=statistics.mean((kept - lead) * FRAME_MS for _, _, kept, _, lead in racing) if racing else None)


def load(root, label=""):
    rows = []
    for run, rep, arm, res in runs(root):
        for p in res.get("peers", []):
            tr = run / f"{p['name']}.trace"
            if p["name"] != "host" and tr.exists():
                a = analyze(tr)
                if a:
                    rows.append(dict(a, arm=label + arm, rep=rep, scenario=res["scenario"], link=p["link"]))
    return rows


def pct(xs, q):
    xs = sorted(xs)
    return xs[min(len(xs) - 1, int(q * len(xs)))] if xs else float("nan")


def mean(rows, key):
    xs = [r[key] for r in rows if r[key] is not None]
    return statistics.mean(xs) if xs else float("nan")


def report(rows, a, b, by_scenario):
    links = [l for l in LINKS if any(r["link"] == l and r["arm"] in (a, b) for r in rows)]
    pick = lambda arm, link: [r for r in rows if r["arm"] == arm and r["link"] == link]
    speed = statistics.median(v for r in rows if r["arm"] in (a, b) for v in r["speed"])
    print(f"\n### {a} vs {b}: {sum(r['arm'] in (a, b) for r in rows)} client-runs; paired by timing, "
          f"95% CIs resampling races within scenario\n")
    print("| Link | Visible freeze, ms per client-race | Ratio | Lag change, ms | Drawn ahead / behind | Glitches > 1 frame |")
    print("|---|---|---|---|---|---|")
    for l in links:
        f = paired_boot(rows, a, b, "freeze_ms", l, ratio_stat)
        g = paired_boot(rows, a, b, "lag_ms", l, diff_stat)
        gl = paired_boot(rows, a, b, "big_glitch", l, ratio_stat)
        ra, rb = pick(a, l), pick(b, l)
        print(f"| {l} | {mean(rb, 'freeze_ms'):.0f} → {mean(ra, 'freeze_ms'):.0f} | "
              + (f"×{f[0]:.2f} [{f[1]:.2f}, {f[2]:.2f}]" if f else "–") + " | "
              + (f"{g[0]:+.1f} [{g[1]:+.1f}, {g[2]:+.1f}]" if g else "–") + " | "
              + f"{mean(ra, 'ahead'):.1%} / {mean(ra, 'behind'):.1%} | {mean(rb, 'big_glitch'):.2%} → {mean(ra, 'big_glitch'):.2%}"
              + (f" (×{gl[0]:.2f} [{gl[1]:.2f}, {gl[2]:.2f}])" if gl and math.isfinite(gl[0]) else "") + " |")
    print(f"\nA moving car covers a median {speed:.0f} units a tick; a wheelbase is about {WHEELBASE:.0f}.\n")
    print(f"| Link | {a}: guess error, units: mean / p95 / p99 / max | p99 in frames of motion | behind error, max |")
    print("|---|---|---|---|")
    for l in links:
        e = [x for r in pick(a, l) for x in r["err"]]
        be = [x for r in pick(a, l) for x in r["behind_err"]]
        if e or be:
            print(f"| {l} | " + (f"{statistics.mean(e):.1f} / {pct(e, .95):.1f} / {pct(e, .99):.1f} / {max(e):.0f}" if e else "–")
                  + f" | {pct(e, .99) / speed:.1f} | " + (f"{max(be):.1f}" if be else "–") + " |")
    if by_scenario:
        print(f"\n| Scenario | Link | Freeze {b} → {a} | Glitches > 1 frame | Lag, ms |")
        print("|---|---|---|---|---|")
        groups = defaultdict(lambda: defaultdict(list))
        for r in rows:
            if r["arm"] in (a, b):
                groups[(r["scenario"], r["link"])][r["arm"]].append(r)
        for (sc, l), g in sorted(groups.items()):
            print(f"| {sc} | {l} | {mean(g[b], 'freeze_ms'):.0f} → {mean(g[a], 'freeze_ms'):.0f} | "
                  f"{mean(g[b], 'big_glitch'):.2%} → {mean(g[a], 'big_glitch'):.2%} | "
                  f"{mean(g[b], 'lag_ms'):.1f} → {mean(g[a], 'lag_ms'):.1f} |")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out")
    ap.add_argument("--pair", action="append", required=True, help="A/B: arm A against arm B")
    ap.add_argument("--with", dest="others", action="append", default=[], metavar="LABEL=OUT")
    ap.add_argument("--by-scenario", action="store_true")
    a = ap.parse_args()
    rows = load(Path(a.out))
    for spec in a.others:
        label, _, root = spec.partition("=")
        rows += load(Path(root), label + ".")
    for pair in a.pair:
        x, _, y = pair.partition("/")
        report(rows, x, y, a.by_scenario)
    return 0


if __name__ == "__main__":
    sys.exit(main())
