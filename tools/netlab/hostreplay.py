#!/usr/bin/env python3
"""Replay the host's per-client input handling (Host_ConsumeClientInputs and Host_UpdateDepth)
offline, on input arrivals recorded by the trace's input lines (S, A, D, B, G; see NetLab.c).

A client paces its uplink by its own clock, never by the host's, so its inputs arrive the same
whichever rule the host runs. Replaying one recording through two rules gives each rule's
behaviour on identical traffic, with none of the run-to-run noise. A recording replayed through
the rule that produced it must reproduce its recorded decisions exactly: that is the check that
the model is the code.

Two depth rules are modelled:
  per-frame     the depth rises a frame on every substituted frame, and decays a frame per 2 s
                counted from the last decay (master before #54)
  per-underrun  it rises a frame once per underrun, and decays a frame per 2 s spent above the
                jitter baseline since the last underrun (#54)

usage:
  hostreplay.py check ROOT --logic ARM=RULE ...   each run through its own build's rule
  hostreplay.py compare ROOT --logic ARM=RULE ... every 60 Hz run through both rules
  hostreplay.py synth [--seeds N] [--out FILE]   synthetic uplinks through both rules

ROOT holds runs as paired.py lays them out (ROOT/repN/ARM/<run>/result.json); --logic names the
rule each arm's build runs (an arm without one is replayed only by compare)."""
import argparse
import json
import math
import random
import struct
import sys
from collections import deque
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from paired import runs  # noqa: E402

NET_MAX_INPUT_DEPTH = 8
NET_INPUT_QUEUE_SIZE = 128
JITTER_WINDOW = 128
RULES = ("per-frame", "per-underrun")
WARMUP_NS = 1_000_000_000


def f32(x):
    """Round to float32. One float32 operation done in double precision and then rounded gives
    the float32 result exactly, so f32(f32(a) op f32(b)) is the C code's arithmetic."""
    return struct.unpack("f", struct.pack("f", x))[0]


def parse(path):
    """The race's info (its R line) and its input events. Every S and A line counts, pre-roll
    ones included; the other kinds only after the last race's R line."""
    lines = Path(path).read_text().splitlines()
    start = max((i for i, l in enumerate(lines) if l.startswith("R ")), default=-1)
    info = dict(kv.split("=", 1) for kv in lines[start].split()[2:]) if start >= 0 else {}
    ev = {"S": [], "A": [], "D": [], "B": [], "G": []}
    for i, l in enumerate(lines):
        p = l.split()
        if not p or p[0] not in ev or (p[0] not in ("S", "A") and i < start):
            continue
        k, t = p[0], int(p[1])
        if k == "S":
            ev[k].append((t, int(p[2])))
        elif k in ("A", "B"):
            ev[k].append((t, int(p[2]), int(p[3])))
        elif k == "D":
            ev[k].append((t, int(p[2]), int(p[3]), int(p[4]), p[5], int(p[6]), int(p[7]), int(p[8])))
        else:
            ev[k].append((t, int(p[2])))
    return info, ev


def p95_baseline(deltas, F):
    """Host_UpdateDepth's P95 recompute, in float32 as the C code does it."""
    n = len(deltas)
    if n == 0:
        return None
    Ff = f32(F)
    tmp = sorted(abs(f32(f32(d) - Ff)) for d in deltas)
    idx = min(max(int(math.ceil(f32(f32(0.95) * f32(n)))) - 1, 0), n - 1)
    return min(max(int(math.ceil(f32(tmp[idx] / Ff))) + 1, 1), NET_MAX_INPUT_DEPTH)


class Client:
    """One client's host-side input state under one rule."""

    def __init__(self, rule, d_init, F):
        assert rule in RULES, rule
        self.rule, self.F = rule, F
        self.queue = deque()
        self.D = d_init
        self.decay = 0.0
        self.valid = False
        self.last_seq = 0
        self.sub_streak = 0
        self.baseline = 0
        self.baseline_sec = 0.0
        self.deltas = deque(maxlen=JITTER_WINDOW)
        self.last_arrival = None

    def arrive(self, t, seq):
        if self.last_arrival is not None:
            self.deltas.append((t - self.last_arrival) / 1e9)
        self.last_arrival = t
        if len(self.queue) < NET_INPUT_QUEUE_SIZE - 1:
            self.queue.append((seq, t))

    def decide(self, t, baseline_event):
        """One host frame. baseline_event: None to model the 4 Hz baseline recompute, else
        (whether the recording recomputed it this frame, the value it got)."""
        while self.queue and self.valid and self.queue[0][0] <= self.last_seq:
            self.queue.popleft()
        B = len(self.queue)
        D = max(self.D, 1)
        out = dict(t=t, B=B, D=D)
        if B == 0:
            if self.sub_streak < 0xFFFF:
                self.sub_streak += 1
            if self.rule == "per-frame":
                if self.D < NET_MAX_INPUT_DEPTH:
                    self.D += 1
            elif self.valid and self.sub_streak == 1:      # NetDepth_AfterUnderrun
                self.decay = 0.0
                if self.D < NET_MAX_INPUT_DEPTH:
                    self.D += 1
            out.update(action="S", seq=self.last_seq, popped=0, arrived=None, valid=self.valid)
            return out
        if B > D + 1:
            to_pop = B - D
            for _ in range(to_pop):
                seq, ta = self.queue.popleft()
            out.update(action="C", seq=seq, popped=to_pop, arrived=ta, valid=True)
        else:
            seq, ta = self.queue.popleft()
            out.update(action="A", seq=seq, popped=1, arrived=ta, valid=True)
        self.last_seq, self.valid, self.sub_streak = seq, True, 0
        self._update_depth(t, baseline_event)
        return out

    def _update_depth(self, t, baseline_event):
        if baseline_event is None:
            now = t / 1e9
            if now - self.baseline_sec >= 0.25:
                b = p95_baseline(self.deltas, self.F)
                if b is not None:
                    self.baseline = b
                    self.D = max(self.D, b)
                self.baseline_sec = now
        elif baseline_event[0]:
            self.baseline = baseline_event[1]
            self.D = max(self.D, self.baseline)
        Ff = f32(self.F)
        if self.rule == "per-frame":
            self.decay = f32(self.decay + Ff)
            if self.decay >= 2.0 and self.D > self.baseline and self.D > 1:
                self.D -= 1
                self.decay = 0.0
        elif self.D <= self.baseline or self.D <= 1:        # NetDepth_Decay
            self.decay = 0.0
        else:
            self.decay = f32(self.decay + Ff)
            if self.decay >= 2.0:
                self.decay = 0.0
                self.D -= 1


def replay(host_ev, player, rule, F, recorded_baseline):
    """One client's recorded arrivals through one rule, at the recorded decision instants."""
    decisions = [d for d in host_ev["D"] if d[1] == player]
    arrivals = [a for a in host_ev["A"] if a[1] == player]
    bevents = [b for b in host_ev["B"] if b[1] == player]
    c = Client(rule, decisions[0][3] if decisions else 1, F)   # its seeded depth: the first D
    out, ai, bi = [], 0, 0
    for k, d in enumerate(decisions):
        t = d[0]
        while ai < len(arrivals) and arrivals[ai][0] < t:
            c.arrive(arrivals[ai][0], arrivals[ai][2])
            ai += 1
        be = None
        if recorded_baseline:
            t_next = decisions[k + 1][0] if k + 1 < len(decisions) else float("inf")
            hit = None
            while bi < len(bevents) and bevents[bi][0] < t_next:
                if bevents[bi][0] > t:
                    hit = bevents[bi][2]
                bi += 1
            be = (hit is not None, hit)
        out.append(c.decide(t, be))
    return decisions, out


def mismatches(decisions, out):
    """Decisions where the replay differs from the recording (queued, depth, action, seq, popped)."""
    return [(d[0], (d[2], d[3], d[4], d[5], d[6]), (o["B"], o["D"], o["action"], o["seq"], o["popped"]))
            for d, o in zip(decisions, out)
            if (d[2], d[3], d[4], d[5], d[6]) != (o["B"], o["D"], o["action"], o["seq"], o["popped"])]


def pct(v, f):
    s = sorted(v)
    return s[min(len(s) - 1, int(f * len(s)))] if s else float("nan")


def client_sends(run):
    """player -> {seq: send time}, and player -> client label, from the run's client traces."""
    sends, labels = {}, {}
    for tr in sorted(run.glob("client*.trace")):
        info, ev = parse(tr)
        if "me" in info:
            p = int(info["me"])
            sends[p] = {seq: t for t, seq in ev["S"]}
            labels[p] = tr.stem
    return sends, labels


def summarize(out, sends, t0, t_end):
    """Input metrics from a second into the race until the client's last input arrives (then it
    has finished and stopped sending, and every frame would be a substitution).

    Input delay, at each host frame: how old the input the host applied or held is, from when
    the client sampled and sent it. It counts a deep queue (every input waits) and an underrun
    (the held input ages) alike, the two things a depth rule trades against each other."""
    body = [o for o in out if t0 + WARMUP_NS <= o["t"] <= t_end]
    delay = [(o["t"] - sends[o["seq"]]) / 1e6 for o in body if o["valid"] and o["seq"] in sends]
    subs = sum(1 for o in body if o["action"] == "S" and o["valid"])
    longest = streak = 0
    for o in body:
        streak = streak + 1 if (o["action"] == "S" and o["valid"]) else 0
        longest = max(longest, streak)
    return dict(frames=len(body), subs=subs, longest_sub=longest,
                coalesced_away=sum(o["popped"] - 1 for o in body if o["action"] == "C"),
                delay_mean=sum(delay) / len(delay) if delay else None, delay_p50=pct(delay, 0.5),
                delay_p95=pct(delay, 0.95), delay_p99=pct(delay, 0.99), delay_max=max(delay, default=None),
                depth_mean=sum(o["D"] for o in body) / len(body) if body else None)


def host_events(run):
    host = run / "host.trace"
    if not host.exists():
        return None, None
    info, ev = parse(host)
    return int(info.get("tick_hz", 60)), ev


def cmd_check(root, logic):
    """Each run of an arm with a known rule through that rule: with the recorded baseline
    recomputes the decisions must match exactly; with the modelled ones, nearly always (the
    game's own clock reads can move a 4 Hz recompute by a frame)."""
    totals = {True: [0, 0], False: [0, 0]}
    for run, rep, arm, result in runs(root):
        hz, ev = host_events(run)
        if arm not in logic or hz != 60 or not ev["D"]:
            continue
        for p in sorted({d[1] for d in ev["D"]}):
            for recorded in (True, False):
                dec, out = replay(ev, p, logic[arm], 1 / hz, recorded)
                bad = mismatches(dec, out)
                totals[recorded][0] += 1
                totals[recorded][1] += bool(bad)
                if bad and recorded:
                    print(f"  MISMATCH {rep} {arm} {result['scenario']} player {p}: {len(bad)} of "
                          f"{len(dec)} decisions, first {bad[0]}")
    if not totals[True][0]:
        print(f"nothing checked: no 60 Hz race of the arms {sorted(logic)} in {root} has a host trace with "
              f"input decisions", file=sys.stderr)
        return 1
    for recorded in (True, False):
        n, bad = totals[recorded]
        print(f"{'recorded' if recorded else 'modelled'} baseline recomputes: {n - bad} of {n} "
              f"client-runs reproduce every decision")
    return 1 if totals[True][1] else 0


def cmd_compare(root, logic, out_file):
    """Each 60 Hz recording's arrivals through both rules: per-client input metrics."""
    rows = []
    for run, rep, arm, result in runs(root):
        hz, ev = host_events(run)
        if hz != 60 or not ev["D"]:
            continue
        sends, labels = client_sends(run)
        links = {p.get("name"): p.get("link") for p in result.get("peers", [])}
        t0 = min(d[0] for d in ev["D"])
        for p in sorted({d[1] for d in ev["D"]}):
            t_end = max((a[0] for a in ev["A"] if a[1] == p), default=0)
            for rule in RULES:
                dec, out = replay(ev, p, rule, 1 / hz, recorded_baseline=False)
                row = dict(rep=rep, arm=arm, scenario=result["scenario"], player=p, client=labels.get(p),
                           link=links.get(labels.get(p)), rule=rule, grace_frames=len(ev["G"]))
                if logic.get(arm) == rule:
                    row["mismatches"] = len(mismatches(dec, out))
                row.update(summarize(out, sends.get(p, {}), t0, t_end))
                rows.append(row)
    if out_file:
        Path(out_file).write_text(json.dumps(rows, indent=0))
    mean = lambda v: sum(v) / len(v) if v else float("nan")
    by = {}
    for r in rows:
        by.setdefault((r["rep"], r["arm"], r["scenario"], r["player"]), {})[r["rule"]] = r
    pairs = [(v["per-frame"], v["per-underrun"]) for v in by.values()
             if len(v) == 2 and v["per-frame"]["delay_mean"] is not None]
    frame_ms = 1000 / 60
    print(f"{len(pairs)} client-runs, each through both rules (per-frame -> per-underrun)")
    for group, kinds in (("wired", ("lan",)), ("jittery", ("wifi", "badwifi", "vpn"))):
        s = [(a, b) for a, b in pairs if a["link"] in kinds]
        if not s:
            continue
        d99 = [b["delay_p99"] - a["delay_p99"] for a, b in s]
        dmax = [b["delay_max"] - a["delay_max"] for a, b in s]
        print(f"  {group} ({len(s)}): mean input delay {mean([a['delay_mean'] for a, b in s]):.1f} -> "
              f"{mean([b['delay_mean'] for a, b in s]):.1f} ms, p99 change {mean(d99):+.1f} ms (more than a "
              f"frame worse in {sum(d > frame_ms for d in d99)}), max change {mean(dmax):+.1f} ms (more than a "
              f"frame worse in {sum(d > frame_ms for d in dmax)}), substituted frames "
              f"{mean([a['subs'] for a, b in s]):.1f} -> {mean([b['subs'] for a, b in s]):.1f} per race "
              f"(more in {sum(b['subs'] > a['subs'] for a, b in s)})")
        for link in kinds:
            t = [(a, b) for a, b in s if a["link"] == link]
            if t:
                print(f"    {link:8} {len(t):4}  delay mean {mean([a['delay_mean'] for a, b in t]):6.1f} -> "
                      f"{mean([b['delay_mean'] for a, b in t]):6.1f}  p99 {mean([a['delay_p99'] for a, b in t]):6.1f} -> "
                      f"{mean([b['delay_p99'] for a, b in t]):6.1f}  subs {mean([a['subs'] for a, b in t]):5.1f} -> "
                      f"{mean([b['subs'] for a, b in t]):5.1f}  depth {mean([a['depth_mean'] for a, b in t]):4.2f} -> "
                      f"{mean([b['depth_mean'] for a, b in t]):4.2f}")
    own = [r for r in rows if "mismatches" in r]
    if own:
        print(f"  replayed through their own build's rule: {len(own)} client-runs, "
              f"{sum(1 for r in own if r['mismatches'])} with any mismatch (modelled baseline recomputes)")
    grace = {}
    for r in rows:
        grace.setdefault(r["arm"], {})[(r["rep"], r["scenario"])] = r["grace_frames"]
    for arm, v in sorted(grace.items()):
        print(f"  {arm}: host frames that waited in the grace re-poll, per race: {mean(list(v.values())):.1f}")
    return 0


# ---------------------------------------------------------------- synthetic uplinks

F = 1 / 60
GRACE_SLEEP = 0.00115      # one SDL_Delay(1) and Net_Pump, as measured in the lab (~2.3 ms for two)


def synth_arrivals(pattern, seed, seconds, d_init):
    """(send time, arrival time) per input. TCP delivers in order: input k arrives at the later
    of input k-1's arrival and its own send time plus its delay."""
    rng = random.Random(seed)
    drift = pattern.get("drift", 0.0)              # the client clock's rate - 1
    sigma = pattern.get("jitter_ms", 0.3) / 1000
    base = pattern.get("base_ms", 1.0) / 1000
    stalls = []
    t = 0.5
    if "stall_every" in pattern:
        while t < seconds:
            stalls.append((t, t + pattern["stall_ms"] / 1000))
            t += pattern["stall_every"]
    if "stall_rate" in pattern:
        t = rng.expovariate(pattern["stall_rate"])
        while t < seconds:
            lo, hi = pattern["stall_range_ms"]
            stalls.append((t, t + rng.uniform(lo, hi) / 1000))
            t += rng.expovariate(pattern["stall_rate"])
    sends = [0.0] * d_init + [k * F / (1 + drift) for k in range(int(seconds / F * (1 + drift)))]  # to `seconds`, on any clock
    out, last, si = [], 0.0, 0
    for s in sends:
        a = s + base + abs(rng.gauss(0, sigma))
        while si < len(stalls) and stalls[si][1] < s:
            si += 1
        for st in stalls[si:si + 2]:
            if st[0] <= a < st[1]:
                a = st[1] + abs(rng.gauss(0, sigma))
        a = max(a, last)
        last = a
        out.append((s, a))
    return out


def synth_race(rule, pattern, seed, seconds=60.0, wifi=True):
    d_init = 6 if wifi else 2
    arr = synth_arrivals(pattern, seed, seconds, d_init)
    c = Client(rule, d_init, F)
    phase = random.Random(seed + 99).uniform(0, F)
    ai, rows = 0, []

    def pump(until):
        nonlocal ai
        while ai < len(arr) and arr[ai][1] <= until:
            c.arrive(int(arr[ai][1] * 1e9), ai)
            ai += 1

    for n in range(int(seconds / F)):
        t = phase + n * F
        pump(t)
        for _ in range(2):            # the bounded grace re-poll, only while the queue is empty
            if c.queue:
                break
            t += GRACE_SLEEP
            pump(t)
        o = c.decide(int(t * 1e9), None)
        if o["valid"]:
            rows.append((t, o, arr[o["seq"]][0]))
    body = [r for r in rows if r[0] > 1.0]
    delay = sorted((t - s) * 1000 for t, o, s in body)
    return dict(mean=sum(delay) / len(delay), p50=pct(delay, 0.5), p95=pct(delay, 0.95), p99=pct(delay, 0.99),
                max=delay[-1], subs=sum(1 for t, o, s in body if o["action"] == "S"),
                away=sum(o["popped"] - 1 for t, o, s in body if o["action"] == "C"))


PATTERNS = {}
for j in (0.1, 1, 3, 8, 15):
    PATTERNS[f"jitter {j} ms"] = dict(jitter_ms=j, base_ms=2)
for every in (1, 2, 5, 10):
    for ms in (30, 60, 120, 250, 500):
        PATTERNS[f"stall {ms} ms every {every} s"] = dict(stall_every=every, stall_ms=ms, jitter_ms=2, base_ms=3)
for rate in (0.2, 0.5, 1, 2):
    PATTERNS[f"random stalls {rate}/s 40-250 ms"] = dict(stall_rate=rate, stall_range_ms=(40, 250), jitter_ms=3, base_ms=3)
PATTERNS["random stalls 0.1/s 300-1000 ms (TCP retransmit)"] = dict(stall_rate=0.1, stall_range_ms=(300, 1000),
                                                                     jitter_ms=2, base_ms=3)
for d in (-0.01, -0.005, -0.001, 0.001, 0.005, 0.01):
    PATTERNS[f"client clock {d * 100:+.1f}%"] = dict(drift=d, jitter_ms=1, base_ms=2)
    PATTERNS[f"client clock {d * 100:+.1f}% + stalls 0.5/s"] = dict(drift=d, stall_rate=0.5, stall_range_ms=(40, 150),
                                                                     jitter_ms=3, base_ms=3)


def cmd_synth(seeds, out_file):
    results = []
    for name, pat in PATTERNS.items():
        for wifi in (True, False):
            for seed in range(seeds):
                results.append(dict(pattern=name, wifi=wifi, seed=seed,
                                    **{rule: synth_race(rule, pat, seed, wifi=wifi) for rule in RULES}))
    if out_file:
        Path(out_file).write_text(json.dumps(results, indent=0))
    a, b = RULES
    worse = [r for r in results if r[b]["p99"] > r[a]["p99"] + 1000 * F or r[b]["max"] > r[a]["max"] + 1000 * F]
    print(f"{len(results)} paired synthetic races over {len(PATTERNS)} patterns; {b} worse than {a} by more "
          f"than a frame at p99 or max: {len(worse)}")
    print(f"{'pattern':48} {'hint':5} {'mean ms':>16} {'p99':>16} {'max':>16} {'subs':>11} {'away':>11}")
    for name in PATTERNS:
        for wifi in (True, False):
            s = [r for r in results if r["pattern"] == name and r["wifi"] == wifi]
            m = lambda k, w: sum(r[w][k] for r in s) / len(s)
            print(f"{name:48} {'wifi' if wifi else 'wired':5}" + "".join(
                f" {m(k, a):7.1f} > {m(k, b):6.1f}" for k in ("mean", "p99", "max")) + "".join(
                f" {m(k, a):4.0f} > {m(k, b):4.0f}" for k in ("subs", "away")))
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=["check", "compare", "synth"])
    ap.add_argument("root", nargs="?", help="results root (check, compare)")
    ap.add_argument("--logic", action="append", default=[], metavar="ARM=RULE",
                    help=f"the depth rule an arm's build runs: {', '.join(RULES)}")
    ap.add_argument("--seeds", type=int, default=20, help="synth: seeds per pattern and connection hint")
    ap.add_argument("--out", help="write the rows as JSON here")
    a = ap.parse_args()
    logic = {}
    for item in a.logic:
        arm, _, rule = item.partition("=")
        if rule not in RULES:
            ap.error(f"--logic {item}: the rule is one of {', '.join(RULES)}")
        logic[arm] = rule
    if a.command == "synth":
        return cmd_synth(a.seeds, a.out)
    if not a.root:
        ap.error(f"{a.command} needs a results root")
    if a.command == "check":
        if not logic:
            ap.error("check needs --logic for the arms to check")
        return cmd_check(Path(a.root), logic)
    return cmd_compare(Path(a.root), logic, a.out)


if __name__ == "__main__":
    sys.exit(main())
