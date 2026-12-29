#!/usr/bin/env python3
"""Paired experiments with the network test bed: race several builds ("arms") with identical
peer timing, then compare them race by race.

A client's freezes depend heavily on where its frames fall against the host's, which is set by
when each peer's display and race loop happened to start. Unpaired runs draw that afresh every
time, so a change's effect drowns in it. Here each (scenario, rep) draws each peer's emulated
vblank offset and race-start offset once, from a seeded RNG, and every arm runs that scenario
with those offsets (netlab.py run --timing), in shuffled order. The arms of a pair then differ
only in their code, and the statistics resample pairs, not runs.

usage:
  paired.py run OUT --arm NAME=BUILD[,tick-hz=N][,grace=N][,env=VAR:VALUE]... [--scenarios a,b] [--reps N]
                [--seed S] [--seconds S] [--runtime R] [--timing JSON] [--parked]
  paired.py stats OUT A/B ...      freeze, judder and lag ratios and differences, paired, 95% CIs
  paired.py phase OUT A/B ...      where the host's decisions settle in its frame, per arm

run lays results out as OUT/repN/ARM/<scenario>-<tag>/ and skips races already there, so an
interrupted series resumes where it stopped. While OUT/PAUSE exists it waits between races (to
free the CPUs for something else without spoiling a race's timing). The timing draws depend
only on --seed, --reps and --scenarios, not on the arms, so an arm added later gets the same
timings as the rest."""
import argparse
import json
import math
import random
import statistics
import subprocess
import sys
import time
from collections import defaultdict
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
from netlab import SCENARIOS  # noqa: E402

FRAME_MS = 1000 / 60
LINKS = ("lan", "wifi", "badwifi", "vpn")


def runs(root):
    """(run directory, rep, arm, result) for every finished run under ROOT/repN/ARM/."""
    for res in sorted(Path(root).glob("rep*/*/*/result.json")):
        run = res.parent
        yield run, run.parent.parent.name, run.parent.name, json.loads(res.read_text())


# ---------------------------------------------------------------- run

def parse_arm(text):
    name, sep, rest = text.partition("=")
    if not sep or not name or not rest:
        raise argparse.ArgumentTypeError(f"{text}: expected NAME=BUILD[,tick-hz=N][,grace=N][,env=VAR:VALUE]...")
    build, *opts = rest.split(",")
    arm = {"name": name, "build": str(Path(build).resolve())}
    for o in opts:
        k, _, v = o.partition("=")
        if k == "env" and ":" in v and v.split(":", 1)[0]:
            arm.setdefault("env", []).append(v.replace(":", "=", 1))	# every peer gets VAR=VALUE
        elif k in ("tick-hz", "grace") and v.isdigit():
            arm[k] = int(v)
        else:
            raise argparse.ArgumentTypeError(f"{text}: unknown option {o}")
    return arm


def plan(scenarios, arms, reps, seed, fixed=None):
    """[(rep, scenario, arm, timing)] in run order."""
    rng = random.Random(seed)              # timing draws only, so the arm list never changes them
    order_rng = random.Random(seed + 1)    # race order within a rep
    out = []
    for rep in range(1, reps + 1):
        timing = {}
        for s in scenarios:
            labels = ["host"] + [f"client{i}" for i in range(1, len(SCENARIOS[s]["clients"]) + 1)]
            timing[s] = fixed or {l: {"vblank": round(rng.uniform(0, 16.667), 3),
                                      "start": 0.0 if l == "host" else round(rng.uniform(0, 16.667), 3)}
                                  for l in labels}
        jobs = [(s, a) for s in scenarios for a in arms]
        order_rng.shuffle(jobs)
        out += [(rep, s, a, timing[s]) for s, a in jobs]
    return out


def stored(dest, scenario):
    """The stored result of this scenario's race in dest, or None if it hasn't run."""
    for r in dest.glob("*/result.json"):
        result = json.loads(r.read_text())
        if result.get("scenario") == scenario:
            return result
    return None


def cmd_run(a):
    out = Path(a.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    scenarios = a.scenarios.split(",") if a.scenarios else list(SCENARIOS)
    unknown = [s for s in scenarios if s not in SCENARIOS]
    if unknown:
        sys.exit(f"unknown scenarios {unknown}; see netlab.py list")
    names = [arm["name"] for arm in a.arm]
    if len(set(names)) != len(names):
        sys.exit("arm names must differ")
    races = plan(scenarios, a.arm, a.reps, a.seed, json.loads(a.timing) if a.timing else None)
    failed = 0
    with open(out / "progress.log", "a", buffering=1) as log:
        log.write(f"PLAN {len(races)} races, seed {a.seed}, arms {','.join(names)}, {time.strftime('%H:%M:%S')}\n")
        for k, (rep, scen, arm, timing) in enumerate(races, 1):
            dest = out / f"rep{rep}" / arm["name"]
            before = stored(dest, scen)
            if before is not None:                         # ran in an earlier invocation: keep its verdict
                if not before.get("pass"):
                    failed += 1
                    log.write(f"{k}/{len(races)} rep{rep} {arm['name']} {scen} FAIL (stored)\n")
                continue
            while (out / "PAUSE").exists():
                time.sleep(5)
            dest.mkdir(parents=True, exist_ok=True)
            tf = dest / f"{scen}.timing.json"
            tf.write_text(json.dumps(timing))
            cmd = [sys.executable, "-I", str(TOOLS / "netlab.py"), "run", scen, "--build", arm["build"],
                   "--out", str(dest), "--timing", str(tf), "--seconds", str(a.seconds)]
            if a.runtime:
                cmd += ["--runtime", a.runtime]
            if "tick-hz" in arm:
                cmd += ["--tick-hz", str(arm["tick-hz"])]
            if "grace" in arm:
                cmd += ["--grace", str(arm["grace"])]
            for kv in arm.get("env", []):
                cmd += ["--peer-env", kv]
            if a.parked:
                cmd += ["--parked"]
            t0 = time.time()
            r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            (dest / f"{scen}.stdout").write_text(r.stdout)
            verdict = "PASS" if r.returncode == 0 and ": PASS" in r.stdout else "FAIL"
            failed += verdict == "FAIL"
            log.write(f"{k}/{len(races)} rep{rep} {arm['name']} {scen} {verdict} exit={r.returncode} "
                      f"{time.time() - t0:.0f}s {time.strftime('%H:%M:%S')}\n")
        log.write(f"DONE {time.strftime('%H:%M:%S')}\n")
    return 1 if failed else 0


# ---------------------------------------------------------------- stats

def collect(root):
    """A row per client-run, and one per race for the host."""
    clients, races = [], []
    for run, rep, arm, r in runs(root):
        host = next((p for p in r.get("peers", []) if p.get("name") == "host"), {})
        races.append(dict(rep=rep, arm=arm, scenario=r["scenario"], link="host", ok=r.get("pass"),
                          tick_hz=r.get("tick_hz"), host_frame_p99=host.get("frame_ms_p99"),
                          host_sim_rate=host.get("sim_rate")))
        for p in r.get("peers", []):
            if p.get("name") == "host" or "hold_ms" not in p:
                continue
            clients.append(dict(rep=rep, arm=arm, scenario=r["scenario"], client=p["name"], link=p.get("link"),
                                ok=r.get("pass"), hold=p["hold_ms"], episodes=p["hold_episodes"],
                                longest=p["longest_hold_frames"], judder=p.get("judder_rms_ms"),
                                lag=p.get("lag_ms_p50"), lag95=p.get("lag_ms_p95"), fps=p.get("fps"),
                                sim_rate=p.get("sim_rate")))
    return clients, races


def paired_boot(rows, a, b, key, link, stat, n=10000, seed=3):
    """stat(arm a's values, arm b's) over the (scenario, rep) pairs holding both, and its 95% CI
    from resampling pairs within each scenario. Returns (value, low, high, pairs) or None."""
    by = defaultdict(lambda: defaultdict(list))
    for x in rows:
        if x["link"] == link and x["arm"] in (a, b) and x[key] is not None:
            by[(x["scenario"], x["rep"])][x["arm"]].append(x[key])
    units = defaultdict(list)
    for (scenario, rep), v in by.items():
        if v[a] and v[b]:
            units[scenario].append((v[a], v[b]))
    if not units:
        return None

    def value(sample):
        return stat([y for u in sample for y in u[0]], [y for u in sample for y in u[1]])

    every = [u for us in units.values() for u in us]
    rng = random.Random(seed)
    boot = []
    for _ in range(n):
        sample = []
        for us in units.values():
            sample += [rng.choice(us) for _ in us]
        boot.append(value(sample))
    boot.sort()
    return value(every), boot[int(0.025 * n)], boot[int(0.975 * n)], len(every)


def ratio_stat(xa, xb):
    mb = statistics.mean(xb)
    return statistics.mean(xa) / mb if mb > 0 else float("inf")


def diff_stat(xa, xb):
    return statistics.mean(xa) - statistics.mean(xb)


def mean_or_na(values, digits=1):
    v = [x for x in values if x is not None]
    return f"{statistics.mean(v):.{digits}f}" if v else "n/a"


def ci_or_na(b, digits):
    """A paired difference and its CI, or n/a where no pair had the value."""
    return f"{b[0]:+.{digits}f} [{b[1]:+.{digits}f}, {b[2]:+.{digits}f}]" if b else "n/a"


def cmd_stats(a):
    clients, races = collect(a.out)
    arms = sorted({x["arm"] for x in races})
    print("races per arm: " + ", ".join(f"{arm} {sum(1 for x in races if x['arm'] == arm)} "
                                         f"({sum(1 for x in races if x['arm'] == arm and not x['ok'])} failed)"
                                         for arm in arms))
    print("\nmean per client-run: freeze ms per race [freezes], judder rms ms, lag behind the host p50 ms")
    for link in LINKS:
        for arm in arms:
            s = [x for x in clients if x["arm"] == arm and x["link"] == link]
            if s:
                print(f"  {link:8} {arm:12} n={len(s):3}  freeze {statistics.mean(x['hold'] for x in s):7.1f} "
                      f"[{statistics.mean(x['episodes'] for x in s):5.1f}]  judder "
                      f"{mean_or_na((x['judder'] for x in s), 2):>5}  lag {mean_or_na(x['lag'] for x in s):>6}")
    for pair in a.pairs:
        x, _, y = pair.partition("/")
        print(f"\n{x} vs {y}, paired by timing (scenario, rep), 95% CI")
        for link in LINKS:
            r = paired_boot(clients, x, y, "hold", link, ratio_stat)
            if not r:
                continue
            e = paired_boot(clients, x, y, "episodes", link, diff_stat)
            j = paired_boot(clients, x, y, "judder", link, diff_stat)
            g = paired_boot(clients, x, y, "lag", link, diff_stat)
            print(f"  {link:8} freeze x{r[0]:.2f} [{r[1]:.2f}, {r[2]:.2f}] ({r[3]} pairs)  freezes/race "
                  f"{e[0]:+.1f} [{e[1]:+.1f}, {e[2]:+.1f}]  judder {ci_or_na(j, 2)} ms  lag {ci_or_na(g, 1)} ms")
        ticks = {r["tick_hz"] for r in races if r["arm"] in (x, y)}
        if len(ticks) > 1:
            print(f"  host     not compared: the arms' sim ticks differ ({', '.join(map(str, sorted(ticks)))} Hz)")
            continue
        h = paired_boot(races, x, y, "host_frame_p99", "host", diff_stat)
        s = paired_boot(races, x, y, "host_sim_rate", "host", diff_stat)
        if h:
            print(f"  host     frame p99 {h[0]:+.3f} [{h[1]:+.3f}, {h[2]:+.3f}] ms  sim rate "
                  f"{s[0]:+.3f} [{s[1]:+.3f}, {s[2]:+.3f}] frames/s ({h[3]} pairs)")
    return 0


# ---------------------------------------------------------------- phase

def host_phase(run):
    """Where in its frame the host decides player 1's input: the decision's time after the race
    start, modulo a 60 Hz frame, at the start, after 5 s (frames 290-310), and settled (from
    frame 300 on). The frame is a cycle: each window's phase is its circular median, and the
    move is a signed offset within half a frame either way. None for a host that isn't on a
    60 Hz tick or ran under 400 frames."""
    lines = (run / "host.trace").read_text().splitlines()
    s = max(i for i, l in enumerate(lines) if l.startswith("R "))
    head = lines[s].split()
    if dict(kv.split("=", 1) for kv in head[2:]).get("tick_hz", "60") != "60":
        return None
    t0, period = int(head[1]), 1e9 / 60
    ph = [((int(l.split()[1]) - t0) % period) / 1e6 for l in lines[s:] if l.startswith("D ") and l.split()[2] == "1"]
    if len(ph) < 400:
        return None
    frame = period / 1e6
    start = circular_median(ph[:3], frame)
    return dict(start=start, settled=circular_median(ph[300:], frame),
                moved=signed_phase(circular_median(ph[290:310], frame) - start, frame))


def signed_phase(d, frame):
    """A phase difference on a cycle of length frame, within half a frame either way."""
    return (d + frame / 2) % frame - frame / 2


def circular_median(xs, frame):
    """The median of phases on a cycle of length frame. Offsets are taken from the samples'
    circular mean, so a window that straddles the frame boundary isn't split across it."""
    a = [2 * math.pi * x / frame for x in xs]
    centre = math.atan2(sum(map(math.sin, a)), sum(map(math.cos, a))) * frame / (2 * math.pi)
    return (centre + statistics.median([signed_phase(x - centre, frame) for x in xs])) % frame


def sign_test(wins, losses):
    """Two-sided exact binomial p for wins against losses (ties dropped)."""
    n, k = wins + losses, min(wins, losses)
    return min(1.0, 2 * sum(math.comb(n, i) for i in range(k + 1)) / 2 ** n) if n else 1.0


def cmd_phase(a):
    rows = {}
    for run, rep, arm, r in runs(a.out):
        if (run / "host.trace").exists():
            try:
                p = host_phase(run)
            except (OSError, ValueError, IndexError) as e:
                print(f"  skipped {run}: unreadable host trace ({e})", file=sys.stderr)
                continue
            if p:
                rows[(r["scenario"], rep, arm)] = p
    arms = sorted({k[2] for k in rows})
    print("how far the host's decision phase moved in the first 5 s of a race (ms)")
    for arm in arms:
        v = sorted(p["moved"] for k, p in rows.items() if k[2] == arm)
        q = lambda f: v[int(f * (len(v) - 1))]
        print(f"  {arm:12} n={len(v):3}  p10 {q(.1):+.2f}  p25 {q(.25):+.2f}  median {q(.5):+.2f}  "
              f"p75 {q(.75):+.2f}  p90 {q(.9):+.2f}  later by more than 2 ms: {sum(1 for x in v if x > 2)}")
    frame = FRAME_MS
    for pair in a.pairs:
        x, _, y = pair.partition("/")
        units = [(rows[(s, r, x)], rows[(s, r, y)]) for (s, r, arm) in rows if arm == x and (s, r, y) in rows]
        later = sum(1 for p, q in units if p["moved"] - q["moved"] > a.tie_ms)
        earlier = sum(1 for p, q in units if p["moved"] - q["moved"] < -a.tie_ms)
        gap = sorted(min((p["settled"] - q["settled"]) % frame, (q["settled"] - p["settled"]) % frame)
                     for p, q in units)
        if gap:
            print(f"  {x} vs {y}: {x}'s phase moved further in {later} pairs, less in {earlier} (ties within "
                  f"{a.tie_ms} ms dropped; sign test p = {sign_test(later, earlier):.3f}); settled phases differ by a median "
                  f"{gap[len(gap) // 2]:.2f} ms, p90 {gap[9 * len(gap) // 10]:.2f} ms ({len(units)} pairs)")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=["run", "stats", "phase"])
    ap.add_argument("out", help="the series' results directory")
    ap.add_argument("pairs", nargs="*", metavar="A/B", help="stats, phase: arms to compare")
    ap.add_argument("--arm", action="append", type=parse_arm, default=[],
                    help="run: NAME=BUILD[,tick-hz=N][,grace=N][,env=VAR:VALUE]...")
    ap.add_argument("--parked", action="store_true", help="run: every race with the cars left at the line")
    ap.add_argument("--scenarios", help="run: comma-separated (default: all)")
    ap.add_argument("--reps", type=int, default=10)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--seconds", type=float, default=30)
    ap.add_argument("--runtime", choices=["podman", "docker", "none"])
    ap.add_argument("--timing", help="run: one fixed timing JSON for every race, instead of drawing them")
    ap.add_argument("--tie-ms", type=float, default=0.25, help="phase: pairs whose moves differ by no more are ties")
    a = ap.parse_args()
    if a.command == "run":
        if not a.arm:
            ap.error("run needs at least one --arm")
        return cmd_run(a)
    return cmd_stats(a) if a.command == "stats" else cmd_phase(a)


if __name__ == "__main__":
    sys.exit(main())
