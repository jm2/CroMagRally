#!/usr/bin/env python3
"""Replay each recorded client-run's host-frame arrivals through two client playout rules:
  play-all  apply every host frame that has arrived, up to the catch-up cap a frame (master
            before the playout reserve)
  reserve   keep 0-2 frames in hand: one more each time a freeze begins once frames flow, one
            fewer after 5 s that never needed one, never the only one (ClientReserve.c)

A client's arrivals don't depend on how it consumes them: the host runs its own clock, and the
client looks on its own vblank grid. So play-all replayed on a play-all recording must reproduce
the recorded freezes frame for frame (the check), and the reserve replayed on the same arrivals
is what that client would have done with it.

The arrivals come from the client trace's F lines (steps applied, ring level after the frame).
After a frame that applied fewer than the cap, play-all leaves the ring empty, so the frames
that had arrived by that look are the frames applied so far. After a frame that hit the cap,
the ring held somewhere up to the logged level; both bounds are replayed (lo, hi).

usage: clientreplay.py ROOT --arms A,B [--pair A/B ...] [--predict R=A ...] [--out FILE]
  --arms     the arms whose builds play all (their recordings can be replayed)
  --pair     freeze ratio A/B, paired by timing, as recorded and with the reserve on both
  --predict  arm R's builds have the reserve: its measured freezes against the replay's
             prediction from arm A's races with the same timing"""
import argparse
import json
import sys
from collections import defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from paired import paired_boot, ratio_stat, runs  # noqa: E402

CATCH_UP = 3                     # gClientCatchUpMax
RESERVE_MAX, CALM_SECONDS = 2, 5
FRAME_MS = 1000 / 60


class Reserve:
    """ClientReserve.c."""

    def __init__(self, fps=60):
        self.reserve, self.low, self.calm, self.limit = 0, None, 0, CALM_SECONDS * fps
        self.started = self.holding = False

    def plan(self, buffered, k):
        return k if buffered <= 0 else min(max(buffered - self.reserve, 1), k)

    def played(self, buffered, applied):
        if applied <= 0:
            if buffered > 0:
                return
            if self.started and not self.holding:
                self.reserve = min(self.reserve + 1, RESERVE_MAX)
                self.low, self.calm = None, 0
            self.holding = True
            return
        self.started, self.holding = True, False
        left = buffered - applied
        self.low = left if self.low is None else min(self.low, left)
        self.calm += 1
        if self.calm >= self.limit:
            if self.reserve > 0 and self.low > 0:
                self.reserve -= 1
            self.low, self.calm = None, 0


def frames(path):
    """(time, steps, ring level, holding) per rendered frame of the trace's last race."""
    lines = path.read_text().splitlines()
    s = max(i for i, l in enumerate(lines) if l.startswith("R "))
    return [(int(p[1]), int(p[3]), int(p[5]), int(p[6])) for p in (l.split() for l in lines[s:]) if p[0] == "F"]


def arrivals(fr, bound):
    """Host frames arrived by each frame's look, from a play-all recording."""
    out, applied = [], 0
    for t, steps, level, _ in fr:
        applied += steps
        out.append(applied + (level if steps >= CATCH_UP and bound == "hi" else 0))
    for i in range(len(out) - 2, -1, -1):         # a later look never sees fewer
        out[i] = min(out[i], out[i + 1])
    return out


def play(arr, rule):
    r, applied, steps_out = Reserve(), 0, []
    for a in arr:
        buffered = a - applied
        if rule == "play-all":
            steps = min(buffered, CATCH_UP)
        else:
            steps = min(r.plan(buffered, CATCH_UP), buffered)
            r.played(buffered, steps)
        applied += steps
        steps_out.append(steps)
    return steps_out


def summarize(steps, times):
    """Freezes between the first and the last applied frame. A held frame counts the time since
    the frame before it, as netlab.py's hold_ms does: frames on a display that isn't 60 Hz
    don't each last 16.7 ms."""
    first = next(i for i, s in enumerate(steps) if s > 0)
    last = max(i for i, s in enumerate(steps) if s > 0)
    held = [i for i in range(first, last + 1) if steps[i] == 0]
    episodes = sum(1 for i in held if steps[i - 1] > 0)
    return {"holds": len(held), "episodes": episodes, "hold_ms": sum(times[i] - times[i - 1] for i in held) / 1e6}


def replay_trace(trace):
    fr = frames(trace)
    if not any(f[1] for f in fr):
        return None
    rec, when = [f[1] for f in fr], [f[0] for f in fr]
    row = {"recorded": summarize(rec, when)}
    for bound in ("lo", "hi"):
        arr = arrivals(fr, bound)
        m, f = play(arr, "play-all"), play(arr, "reserve")
        row[f"play_all_{bound}"] = dict(summarize(m, when), mismatch=sum(1 for x, y in zip(m, rec) if x != y))
        behind, cm, cf = [], 0, 0
        for x, y in zip(m, f):
            cm, cf = cm + x, cf + y
            behind.append(cm - cf)
        b = behind[next(i for i, s in enumerate(m) if s > 0):]
        row[f"reserve_{bound}"] = dict(summarize(f, when), behind_mean_ms=sum(b) / len(b) * FRAME_MS,
                                       behind_max_frames=max(b), frames_behind_share=sum(1 for x in b if x) / len(b))
    return row


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("root")
    ap.add_argument("--arms", required=True, help="comma-separated arms whose builds play all")
    ap.add_argument("--pair", action="append", default=[], metavar="A/B")
    ap.add_argument("--predict", action="append", default=[], metavar="R=A")
    ap.add_argument("--out", help="write the rows as JSON here")
    a = ap.parse_args()
    arms = a.arms.split(",")
    predicted = {r: src for r, _, src in (x.partition("=") for x in a.predict)}
    rows, measured = [], {}
    for run, rep, arm, r in runs(a.root):
        if (arm not in arms and arm not in predicted) or r.get("tick_hz", 60) != 60:
            continue
        for p in r.get("peers", []):
            if p["name"] == "host" or "hold_ms" not in p or not (run / f"{p['name']}.trace").exists():
                continue
            if arm in predicted:
                timed = frames(run / f"{p['name']}.trace")
                steps = [f[1] for f in timed]
                if any(steps):
                    measured[(arm, r["scenario"], rep, p["name"])] = (p["link"], summarize(steps, [f[0] for f in timed])["hold_ms"])
                if arm not in arms:
                    continue
            row = replay_trace(run / f"{p['name']}.trace")
            if row:
                row.update(rep=rep, arm=arm, scenario=r["scenario"], client=p["name"], link=p["link"],
                           display_hz=p.get("display_hz"), result_hold_ms=p["hold_ms"])
                rows.append(row)
    if a.out:
        Path(a.out).write_text(json.dumps(rows))
    if not rows:
        print(f"no client recordings to replay: no 60 Hz race of the arms {arms} in {a.root} has a client trace "
              f"with an applied frame", file=sys.stderr)
        return 1
    bad = [(x["rep"], x["arm"], x["scenario"], x["client"]) for x in rows if x["play_all_lo"]["mismatch"]]
    print(f"{len(rows)} client-runs; play-all replayed reproduces the recording frame for frame in "
          f"{len(rows) - len(bad)}" + (f"; mismatches: {bad[:8]}" if bad else ""))
    mean = lambda v: sum(v) / len(v)
    agg = defaultdict(lambda: defaultdict(list))
    for x in rows:
        g = agg[(x["arm"], x["link"])]
        g["rec"].append(x["recorded"]["hold_ms"])
        for b in ("lo", "hi"):
            g[f"res_{b}"].append(x[f"reserve_{b}"]["hold_ms"])
            g[f"behind_{b}"].append(x[f"reserve_{b}"]["behind_mean_ms"])
        g["worse"].append(x["reserve_lo"]["holds"] > x["play_all_lo"]["holds"])
        g["max_behind"].append(max(x["reserve_lo"]["behind_max_frames"], x["reserve_hi"]["behind_max_frames"]))
    print(f"{'arm':12} {'link':8} {'n':>4}  {'freeze ms/race recorded':>23}  {'with the reserve (lo..hi)':>25}  "
          f"{'added lag ms (lo..hi)':>21}  worse  max frames behind")
    for (arm, link), g in sorted(agg.items()):
        print(f"{arm:12} {link:8} {len(g['rec']):4}  {mean(g['rec']):23.1f}  {mean(g['res_lo']):13.1f} .. "
              f"{mean(g['res_hi']):8.1f}  {mean(g['behind_lo']):10.2f} .. {mean(g['behind_hi']):6.2f}  "
              f"{sum(g['worse']):5}  {max(g['max_behind'])}")
    for pair in a.pair:
        x, _, y = pair.partition("/")
        print(f"\n{x} vs {y}, paired by timing, freeze ratio (95% CI)")
        for key, label in (("recorded", "as recorded"), ("reserve_lo", "both with the reserve")):
            flat = [dict(arm=r["arm"], rep=r["rep"], scenario=r["scenario"], link=r["link"], v=r[key]["hold_ms"])
                    for r in rows]
            for link in ("lan", "wifi", "badwifi", "vpn"):
                b = paired_boot(flat, x, y, "v", link, ratio_stat)
                if b:
                    print(f"  {label:22} {link:8} x{b[0]:.2f} [{b[1]:.2f}, {b[2]:.2f}] ({b[3]} pairs)")
    for arm, src in predicted.items():
        pred = {(x["scenario"], x["rep"], x["client"]): x["reserve_lo"]["hold_ms"] for x in rows if x["arm"] == src}
        print(f"\n{arm}'s measured freezes against the replay's prediction from {src}'s races (ms per race)")
        for link in ("lan", "wifi", "badwifi", "vpn"):
            both = [(v[1], pred[k[1:]]) for k, v in measured.items() if k[0] == arm and v[0] == link and k[1:] in pred]
            if both:
                print(f"  {link:8} measured {mean([m for m, _ in both]):7.1f}  predicted {mean([q for _, q in both]):7.1f}"
                      f"  ({len(both)} client-runs)")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
