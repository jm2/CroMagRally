#!/usr/bin/env python3
"""Network test bed: race a host and LAN clients, each on its own CPU and emulated display,
with every client's TCP link run through an impairment proxy, then check the race and
measure how it played. See README.md.

usage:
  netlab.py image   [--runtime R]                  build the container image (Podman/Docker)
  netlab.py build   [--runtime R] [--build DIR]    build the game with -DCMR_NETLAB=ON
  netlab.py run SCENARIO... [--runtime R] [--build DIR] [--seconds S] [--repeat N] [--out DIR]
  netlab.py list                                    the scenarios and link profiles
  netlab.py compare RESULT.json...                  mean metrics per scenario, build and peer

R is podman (the default when installed), docker, or none: plain processes on loopback,
pinned with taskset. A run exits non-zero only when the race itself went wrong (a peer
failed or crashed, peers disagreed, a desync): the timings it reports are measurements,
too machine-dependent to gate on.
"""

import argparse
import contextlib
import fcntl
import glob
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import socket
import statistics
import subprocess
import sys
import threading
import time

TOOLS = Path(__file__).resolve().parent
TREE = TOOLS.parent.parent
IMAGE = "cmr-netlab"
NETWORK = "cmrlab"
GAME_PORT = 49000
PROXY_PORT = 41000
FAILURE_MARKERS = ("ERROR: AddressSanitizer", "runtime error:", "Game Fatal Alert:",
                   "NetGameFatalError", "SEED DESYNC", "POSITION DESYNC")
GRID = re.compile(r"SMOKE: net race track \d+ player (\d+)/\d+ simulated (\d+) frames with (\d+) cars, "
                  r"(\d+) CPU POW uses")

# One-way link profiles (wanproxy.py documents the fields). Each client's link uses its
# profile both ways, with the client's own seed.
LINKS = {
    "lan":      {"base_ms": 0.15, "jitter_ms": 0.1},
    "wifi":     {"base_ms": 2.5, "jitter_ms": 3.0, "spike_hz": 0.35, "spike_ms": [40, 150]},
    "badwifi":  {"base_ms": 4.0, "jitter_ms": 8.0, "spike_hz": 0.8, "spike_ms": [60, 250],
                 "loss_p": 0.002, "rtt_ms": 12},
    "vpn":      {"base_ms": 30.0, "jitter_ms": 3.0, "loss_p": 0.005, "rtt_ms": 62},
}

# Each peer: hz, the emulated vsync'd display (0: uncapped); cpu, the CPU it is pinned to
# (an index into the CPUs this process may use, wrapping); cpus, an optional CPU quota (a
# slow machine); norender, the null renderer (a GPU that costs nothing, so the display
# rate is exact; without it the GPU is llvmpipe on one core, a weak one); link (clients).
# The proxy shares the last CPU.
N = dict(norender=True)
SCENARIOS = {
    "mixed-lan": dict(
        doc="mixed displays on a wired LAN, one weak-GPU client",
        host=dict(hz=144, cpu=0, **N),
        clients=[dict(hz=60, cpu=1, link="lan", **N),
                 dict(hz=240, cpu=1, link="lan", **N),
                 dict(hz=60, cpu=2, link="lan"),
                 dict(hz=165, cpu=3, link="lan", **N)]),
    "mixed-wifi": dict(
        doc="mixed displays, two clients on jittery WiFi",
        host=dict(hz=120, cpu=0, **N),
        clients=[dict(hz=60, cpu=1, link="wifi", **N),
                 dict(hz=165, cpu=1, link="lan", **N),
                 dict(hz=75, cpu=2, link="badwifi", **N),
                 dict(hz=240, cpu=3, link="wifi", **N)]),
    "weak-client": dict(
        doc="one client's CPU far below its display rate",
        host=dict(hz=144, cpu=0, **N),
        clients=[dict(hz=60, cpu=1, cpus=0.4, link="lan"),
                 dict(hz=240, cpu=2, link="lan", **N),
                 dict(hz=60, cpu=3, link="wifi", **N)]),
    "weak-host": dict(
        doc="the host renders slowly (weak GPU): a bursty downlink",
        host=dict(hz=60, cpu=0),
        clients=[dict(hz=144, cpu=1, link="lan", **N),
                 dict(hz=60, cpu=2, link="wifi", **N),
                 dict(hz=240, cpu=3, link="lan", **N)]),
    "vpn": dict(
        doc="one client over a 60 ms RTT lossy VPN-like link",
        host=dict(hz=120, cpu=0, **N),
        clients=[dict(hz=60, cpu=1, link="vpn", **N),
                 dict(hz=144, cpu=2, link="lan", **N),
                 dict(hz=90, cpu=3, link="wifi", **N)]),
    "uniform-60": dict(
        doc="everyone on a 60 Hz display",
        host=dict(hz=60, cpu=0, **N),
        clients=[dict(hz=60, cpu=1, link="lan", **N),
                 dict(hz=60, cpu=2, link="wifi", **N),
                 dict(hz=60, cpu=3, link="lan", **N)]),
    "uniform-60-wired": dict(
        doc="uniform-60, the WiFi client reporting a wired connection",
        host=dict(hz=60, cpu=0, **N),
        clients=[dict(hz=60, cpu=1, link="lan", **N),
                 dict(hz=60, cpu=2, link="wifi", hint=0, **N),
                 dict(hz=60, cpu=3, link="lan", **N)]),
    "links-60": dict(
        doc="60 Hz displays, one client on each kind of link",
        host=dict(hz=60, cpu=0, **N),
        clients=[dict(hz=60, cpu=1, link="lan", **N),
                 dict(hz=60, cpu=1, link="wifi", **N),
                 dict(hz=60, cpu=2, link="badwifi", **N),
                 dict(hz=60, cpu=3, link="vpn", **N)]),
    "lan-quick": dict(
        doc="a quick correctness check: a 60 Hz host, a 144 Hz client on a wired LAN, a 60 Hz one on WiFi",
        host=dict(hz=60, cpu=0, **N),
        clients=[dict(hz=144, cpu=1, link="lan", **N),
                 dict(hz=60, cpu=2, link="wifi", **N)]),
}


def sh(*args, check=True):
    r = subprocess.run(list(args), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if check and r.returncode != 0:
        raise RuntimeError(f"{' '.join(args)} failed:\n{r.stdout}")
    return (r.stdout or "").strip()


def short_hash(path):
    return hashlib.sha1(str(path).encode()).hexdigest()[:8]


def build_tag(build):
    """A build's name in output directories: a directory directly in the source tree by its
    name (build-netlab); any other, deeper in the tree or outside it, by its name and a hash
    of its full path (build-1a2b3c4d), so two builds don't share one."""
    if build.parent == TREE:
        return build.name
    return f"{build.name}-{short_hash(build)}"


@contextlib.contextmanager
def claim(out):
    """Hold a lock on a run's output directory, whose hash names its containers, so a second
    run into the same directory stops rather than removing the first one's peers. The kernel
    drops the lock when its process ends, so a killed run never blocks the next one, which
    removes the containers it left."""
    out.mkdir(parents=True, exist_ok=True)
    with open(out / ".netlab.lock", "w") as f:
        try:
            fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            sys.exit(f"{out} is in use by another netlab run: give this one its own --out")
        yield


def free_ports(n):
    """n distinct free loopback ports: each socket stays bound until all are picked, so the
    system cannot hand the same port out twice."""
    socks = [socket.socket() for _ in range(n)]
    try:
        for s in socks:
            s.bind(("127.0.0.1", 0))
        return [s.getsockname()[1] for s in socks]
    finally:
        for s in socks:
            s.close()


# ---------------------------------------------------------------- runtimes

class Runtime:
    """How peers start: in containers (podman, docker), each with its own network stack on
    a bridge, or as plain processes on loopback (none)."""

    def __init__(self, name):
        self.name = name
        self.container = name != "none"
        self.cpu_list = sorted(os.sched_getaffinity(0))
        self.notes = []
        self.mounts = [TREE]                                  # read-only in every peer's container
        if not self.container:
            self.can_pin = shutil.which("taskset") is not None
            self.can_quota = False
            if not self.can_pin:
                self.notes.append("taskset not found: peers are not pinned to CPUs")
            return
        if not shutil.which(name):
            sys.exit(f"{name} is not installed (try --runtime none)")
        self.can_pin, self.can_quota = self._cgroup_controllers()
        if not self.can_pin:
            self.notes.append("the cpuset cgroup controller is not delegated: peers are not pinned "
                              "(README.md, rootless Podman)")
        if not self.can_quota:
            self.notes.append("the cpu cgroup controller is not delegated: CPU quotas are ignored")

    def _cgroup_controllers(self):
        if self.name == "podman":
            info = json.loads(sh("podman", "info", "--format", "json"))
            controllers = info.get("host", {}).get("cgroupControllers") or []
            return "cpuset" in controllers, "cpu" in controllers
        info = json.loads(sh("docker", "info", "--format", "{{json .}}"))
        return bool(info.get("CPUSet", True)), bool(info.get("CpuCfsQuota", True))

    def cpu(self, index):
        return str(self.cpu_list[index % len(self.cpu_list)])

    def ensure_network(self):
        """Create the shared network if it is missing. Two runs starting together can both find
        it missing: the second create then fails, which is fine once the network exists."""
        def exists():
            return subprocess.run([self.name, "network", "inspect", NETWORK], stdout=subprocess.DEVNULL,
                                  stderr=subprocess.DEVNULL).returncode == 0
        if exists():
            return
        try:
            sh(self.name, "network", "create", NETWORK)
        except RuntimeError:
            if not exists():
                raise

    def remove(self, name):
        if self.container:
            subprocess.run([self.name, "rm", "-f", name], stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL)

    def ip(self, name):
        for _ in range(100):
            ip = sh(self.name, "inspect", "-f", f"{{{{.NetworkSettings.Networks.{NETWORK}.IPAddress}}}}",
                    name, check=False)
            if re.fullmatch(r"\d+\.\d+\.\d+\.\d+", ip):
                return ip
            time.sleep(0.1)
        raise RuntimeError(f"no address for {name}")


class Peer:
    """A game instance or the proxy: its output is collected as it arrives."""

    def __init__(self, rt, label, argv, out, cpu=None, cpus=None, env=None):
        self.rt = rt
        self.label = label                                    # host, client1, wan: in results and file names
        # Containers are named after the run's output directory too, so runs into different
        # directories never remove each other's peers, while a rerun into the same one still
        # clears anything a killed run left behind.
        self.name = f"netlab-{short_hash(out)}-{label}" if rt.container else label
        self.lines, self.stamped = [], []
        self.epoch = time.monotonic()
        self.events = {}
        self.eof = False
        self.lock = threading.Lock()                          # lines, events and eof: the reader thread's too
        env = dict(env or {})
        if rt.container:
            rt.remove(self.name)
            cmd = [rt.name, "run", "--rm", "--name", self.name, "--network", NETWORK, "--shm-size", "256m",
                   "--security-opt", "label=disable"]         # no SELinux relabeling of the source tree
            for m in rt.mounts:
                cmd += ["-v", f"{m}:{m}:ro"]
            cmd += ["-v", f"{out}:{out}", "-w", str(out)]
            if cpu is not None and rt.can_pin:
                cmd += ["--cpuset-cpus", rt.cpu(cpu)]
            if cpus and rt.can_quota:
                cmd += ["--cpus", str(cpus)]
            for k, v in env.items():
                cmd += ["-e", f"{k}={v}"]
            cmd += [IMAGE, *argv]
            popen_env = None
        else:
            cmd = (["taskset", "-c", rt.cpu(cpu)] if cpu is not None and rt.can_pin else []) + argv
            popen_env = {**os.environ, **env}
        self.process = subprocess.Popen(cmd, env=popen_env, cwd=out, stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT, text=True, errors="replace")
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()

    def _read(self):
        for line in self.process.stdout:
            with self.lock:
                self.lines.append(line)
                self.stamped.append(f"{time.monotonic() - self.epoch:7.2f} {line}")
                ready = [ev for key, ev in self.events.items() if key in line]
            for ev in ready:
                ev.set()
        with self.lock:
            self.eof = True
            ready = list(self.events.values())
        for ev in ready:
            ev.set()

    def wait_for(self, text, timeout):
        """Whether the peer printed text within timeout; False at once if it has already
        exited without printing it."""
        with self.lock:
            if any(text in l for l in self.lines):
                return True
            if self.eof:
                return False
            ev = self.events.setdefault(text, threading.Event())
        ev.wait(timeout)
        with self.lock:
            return any(text in l for l in self.lines)

    def address(self):
        return self.rt.ip(self.name) if self.rt.container else "127.0.0.1"

    def stop(self):
        if self.process.poll() is None:
            if self.rt.container:
                self.rt.remove(self.name)
            else:
                self.process.terminate()
        self.wait(10)

    def wait(self, timeout):
        try:
            self.process.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            self.rt.remove(self.name)
            self.process.kill()
            self.process.wait()
            self.lines.append("<killed on timeout>\n")
        self.reader.join(5)

    @property
    def output(self):
        return "".join(self.lines)


def game_peer(rt, label, binary, spec, args, out, timing=None, grace=None, peer_env=None):
    home = out / f"home-{label}"
    home.mkdir(exist_ok=True)
    env = dict(SDL_VIDEODRIVER="offscreen", SDL_AUDIODRIVER="dummy", LIBGL_ALWAYS_SOFTWARE="1",
               LP_NUM_THREADS="1", XDG_CONFIG_HOME=str(home), XDG_CACHE_HOME=str(home),
               CMR_NETLAB_TRACE=str(out / f"{label}.trace"), CMR_NETLAB_HZ=str(spec.get("hz", 0)))
    if spec.get("norender"):
        env["CMR_NETLAB_NORENDER"] = "1"
    if timing and label in timing:
        env["CMR_NETLAB_EPOCH_NS"] = str(timing["epoch_ns"])
        env["CMR_NETLAB_VBLANK_OFFSET_MS"] = str(timing[label].get("vblank", 0))
        env["CMR_NETLAB_START_OFFSET_MS"] = str(timing[label].get("start", 0))
    # The lab's links are all wired as far as the OS knows; report the link the scenario models,
    # so a WiFi client seeds the host's input depth as a real one would.
    env["CMR_NETLAB_WIFI"] = str(spec.get("hint", 1 if spec.get("link") in ("wifi", "badwifi") else 0))
    if grace is not None:
        env["CMR_NETLAB_GRACE"] = str(grace)
    env.update(peer_env or {})
    return Peer(rt, label, [str(binary), *args], out, spec["cpu"], spec.get("cpus"), env)


# ---------------------------------------------------------------- trace analysis

def pct(values, f):
    if not values:
        return float("nan")
    s = sorted(values)
    return s[min(len(s) - 1, int(f * len(s)))]


def load_trace(path):
    """The last race in a trace: its R fields, and its F lines as tuples
    (t, sim, stepped, alpha, buffered, holding, subs, coalesces, skipped, depth, per-client), each
    per-client entry (subs, coalesces, skipped, target depth, queued), as NetLab.c describes."""
    if not path.exists():
        return None
    info, frames = {}, []
    for line in path.read_text().splitlines():
        parts = line.split()
        if not parts:
            continue
        if parts[0] == "R":
            info = dict(kv.split("=", 1) for kv in parts[2:])
            frames = []
        elif parts[0] == "F" and len(parts) >= 11:
            per = tuple(tuple(int(x) for x in tok.split(":")) for tok in parts[11:])
            frames.append((int(parts[1]), int(parts[2]), int(parts[3]), float(parts[4]),
                           *(int(p) for p in parts[5:11]), per))
    return dict(info=info, frames=frames)


def tick_times(frames):
    """When (ns) each sim frame index was first shown."""
    first = {}
    for f in frames:
        first.setdefault(f[1], f[0])
    reached, last = {}, None
    for sim in sorted(first):
        for k in range(sim if last is None else last + 1, sim + 1):
            reached[k] = first[sim]
        last = sim
    return reached


def analyze(name, trace, tick_hz, race_frames, host_ticks=None):
    fr = trace["frames"]
    if len(fr) < 10:
        return {"name": name, "error": "too few frames"}
    # Skip the first second (frames right after loading) and anything past the race's frame
    # count (a smoke host keeps racing alone until its clients have left).
    t0 = fr[0][0]
    body = [f for f in fr if f[0] - t0 > 1e9 and f[1] <= race_frames]
    if len(body) < 10:
        return {"name": name, "error": "too few frames"}
    ts = [f[0] for f in body]
    dt = [(b - a) / 1e6 for a, b in zip(ts, ts[1:])]
    dur = (ts[-1] - ts[0]) / 1e9
    hist = {}
    for f in body:
        hist[f[2]] = hist.get(f[2], 0) + 1
    # The sim time on screen (s) against the wall clock: judder is how far each frame's
    # advance of the one differs from the other's.
    shown = [(f[1] - 1 + f[3]) / tick_hz for f in body]
    err = [((s1 - s0) - (b - a) / 1e9) * 1000 for (a, s0), (b, s1) in zip(zip(ts, shown), zip(ts[1:], shown[1:]))]
    res = {
        "name": name,
        "frames": len(body),
        "fps": round(len(body) / dur, 1) if dur > 0 else 0,
        "frame_ms_p50": round(pct(dt, 0.5), 2),
        "frame_ms_p99": round(pct(dt, 0.99), 2),
        "frame_ms_max": round(max(dt), 1),
        "sim_rate": round((body[-1][1] - body[0][1]) / dur, 2) if dur > 0 else 0,
        "steps_per_frame": dict(sorted(hist.items())),
        "judder_rms_ms": round((sum(e * e for e in err) / len(err)) ** 0.5, 2),
        "judder_p99_ms": round(pct([abs(e) for e in err], 0.99), 2),
        "judder_max_ms": round(max(abs(e) for e in err), 1),
        "frozen_frames": sum(1 for a, b in zip(shown, shown[1:]) if b == a),
    }
    if body[0][5] >= 0:                                       # a client
        runs, run = [], 0
        for f in body:
            if f[5]:
                run += 1
            elif run:
                runs.append(run)
                run = 0
        if run:
            runs.append(run)
        res["hold_frames"] = sum(f[5] for f in body)
        res["hold_ms"] = round(sum((b[0] - a[0]) / 1e6 for a, b in zip(body, body[1:]) if b[5]), 1)
        res["hold_episodes"] = len(runs)
        res["longest_hold_frames"] = max(runs) if runs else 0
        res["buffered_p50"] = pct([f[4] for f in body], 0.5)
        res["buffered_max"] = max(f[4] for f in body)
        if host_ticks:
            mine = tick_times(body)
            lag = [(mine[k] - host_ticks[k]) / 1e6 for k in mine if k in host_ticks]
            if lag:
                res["lag_ms_p50"] = round(pct(lag, 0.5), 1)
                res["lag_ms_p95"] = round(pct(lag, 0.95), 1)
                res["lag_ms_max"] = round(max(lag), 1)
    else:                                                     # the host: its clients' input queues
        frame_ms = 1000.0 / tick_hz
        half = [f for f in body if f[1] > race_frames // 2]   # empty if the race stopped early
        per = {}
        for i in range(min(len(body[0][10]), len(body[-1][10]))):
            first, last = body[0][10][i], body[-1][10][i]
            depths = [f[10][i][3] for f in body]               # the target depth
            v = per[f"p{i + 2}"] = {
                "substituted_ms": round((last[0] - first[0]) * frame_ms),
                "coalesced_away_ms": round((last[2] - first[2]) * frame_ms),
                "depth_ms_p50": round(pct(depths, 0.5) * frame_ms, 1),
                "depth_ms_max": round(max(depths) * frame_ms, 1),
            }
            if len(first) > 4:                                 # inputs actually queued (newer traces)
                queued = [f[10][i][4] for f in body]
                v["queued_ms_p50"] = round(pct(queued, 0.5) * frame_ms, 1)
                v["queued_ms_p95"] = round(pct(queued, 0.95) * frame_ms, 1)
            if half:
                h0, h1 = half[0][10][i], half[-1][10][i]
                v["second_half_substituted_ms"] = round((h1[0] - h0[0]) * frame_ms)
                v["second_half_depth_ms_p50"] = round(pct([f[10][i][3] for f in half], 0.5) * frame_ms, 1)
        res["client_inputs"] = per
    return res


# ---------------------------------------------------------------- run

def check(peers, host):
    """The race's correctness, as Tests/NetworkSmokeTests.py checks it."""
    problems = []
    for p in peers:
        if p.process.returncode != 0:
            problems.append(f"{p.name} exited with {p.process.returncode}")
        for m in FAILURE_MARKERS:
            if m in p.output:
                problems.append(f"{p.name} reported {m}")
    grids = {}
    for p in peers:
        g = [m.groups() for m in GRID.finditer(p.output)]
        if len(g) != 1:
            problems.append(f"{p.name}: {len(g)} race reports")
        else:
            grids[p.name] = g[0]
    if len({g[1:] for g in grids.values()}) > 1:
        problems.append(f"peers raced different grids or frame counts: {grids}")
    if "SMOKE: net race host saw all clients leave" not in host.output:
        problems.append("the host did not see every client leave")
    return problems


def run(rt, scenario_name, build, seconds, tick_hz, out, timing=None, grace=None, parked=False, peer_env=None):
    sc = SCENARIOS[scenario_name]
    binary = build / "CroMagRally"
    if not binary.exists():
        sys.exit(f"no {binary}: build it first (netlab.py build)")
    frames = int(seconds * tick_hz)
    out.mkdir(parents=True, exist_ok=True)
    for p in out.glob("*.trace"):
        p.unlink()
    started = time.monotonic()
    deadline = started + 120 + seconds * 3
    peers, proxy = [], None
    result = {"scenario": scenario_name, "doc": sc["doc"], "build": str(build), "seconds": seconds,
              "runtime": rt.name, "notes": rt.notes, "pass": False, "problems": []}
    if timing:
        # Every peer's emulated vblanks and race start sit on one grid from this instant, at the
        # offsets given, so two runs with the same timing differ only in their code.
        timing = dict(timing, epoch_ns=time.monotonic_ns())
        result["timing"] = {k: v for k, v in timing.items() if k != "epoch_ns"}
    if grace is not None:
        result["grace"] = grace
    # Driven (the default): the host fills the empty seats with CPU cars and the AI drives every
    # human seat on every peer, so cars race the track as in a real game, with its CPU load and
    # terrain streaming. Parked: nobody touches the controls, as every run before this option.
    result["cars"] = "parked" if parked else "driven"
    peer_env = dict(peer_env or {})
    if not parked:
        peer_env.setdefault("CMR_NETLAB_AUTOPILOT", "1")
    if peer_env:
        result["peer_env"] = peer_env
    try:
        # Containers each have their own address; plain processes share loopback.
        ports = ([GAME_PORT] + [PROXY_PORT + i for i in range(1, len(sc["clients"]) + 1)] if rt.container
                 else free_ports(1 + len(sc["clients"])))
        game_port = ports[0]
        host = game_peer(rt, "host", binary, sc["host"],
                         ["--host", "--track", "1", "--port", str(game_port), "--no-vsync",
                          "--smoke-test-frames", str(frames), "--smoke-net-players", str(1 + len(sc["clients"]))]
                         + ([] if parked else ["--smoke-cpu-fill"]), out, timing, grace, peer_env)
        peers.append(host)
        if not host.wait_for("SMOKE: host lobby open", 60):
            raise RuntimeError("the host's lobby never opened")
        host_addr = host.address()

        links = []
        for i, c in enumerate(sc["clients"], 1):
            profile = LINKS[c["link"]]
            links.append({"listen": ports[i],
                          "bind": "0.0.0.0" if rt.container else "127.0.0.1",
                          "target": [host_addr, game_port], "seed": i, "up": profile, "down": profile})
        (out / "proxy.json").write_text(json.dumps(links, indent=1))
        python = ["python3"] if rt.container else [sys.executable, "-I"]
        proxy = Peer(rt, "wan", [*python, "-u", str(TOOLS / "wanproxy.py"), str(out / "proxy.json")],
                     out, cpu=3)
        if not proxy.wait_for("PROXY READY", 30):
            raise RuntimeError("the proxy failed:\n" + proxy.output)
        wan_addr = proxy.address()

        for i, c in enumerate(sc["clients"], 1):
            peers.append(game_peer(rt, f"client{i}", binary, c,
                                   ["--join-address", f"{wan_addr}:{links[i - 1]['listen']}", "--no-vsync",
                                    "--smoke-test-frames", str(frames)], out, timing, grace, peer_env))
        for p in peers:
            p.wait(max(1, deadline - time.monotonic()))
        time.sleep(0.5)
        proxy.stop()
        result["proxy"] = [l.strip() for l in proxy.lines if "chunks" in l or "failed" in l]
        result["problems"] = check(peers, host)
        result["pass"] = not result["problems"]
    except Exception as e:
        result["problems"].append(f"{type(e).__name__}: {e}")
    finally:
        for p in peers + ([proxy] if proxy else []):
            p.stop()
            (out / f"{p.label}.log").write_text("".join(p.stamped))
        result["wall_s"] = round(time.monotonic() - started, 1)

    # Measurements: a trace that is missing, unreadable (a peer killed mid-line) or cannot be
    # analyzed is recorded as such on its peer, never lost with the run; without the host's,
    # clients are measured without their lag behind it.
    def read(label):
        try:
            return load_trace(out / f"{label}.trace"), None
        except Exception as e:
            return None, f"unreadable trace: {type(e).__name__}: {e}"

    host_trace, host_error = read("host")
    host_ticks = None
    if host_trace:
        try:
            hz = int(host_trace["info"].get("tick_hz", tick_hz))
            host_ticks = tick_times(host_trace["frames"])
            tick_hz = hz
            result["tick_hz"] = tick_hz
        except Exception as e:
            host_trace, host_error = None, f"unreadable trace: {type(e).__name__}: {e}"
    if peers:
        result["peers"] = []
        for p, spec in zip(peers, [sc["host"], *sc["clients"]]):
            trace, error = (host_trace, host_error) if p is peers[0] else read(p.label)
            player = 0
            try:
                if trace:
                    player = int(trace["info"].get("me", -1)) + 1
                    a = analyze(p.label, trace, tick_hz, frames, None if p is peers[0] else host_ticks)
                else:
                    a = {"name": p.label, "error": error or "no trace (is the build -DCMR_NETLAB=ON?)"}
            except Exception as e:
                a = {"name": p.label, "error": f"analysis failed: {type(e).__name__}: {e}"}
            a.update(player=player, display_hz=spec.get("hz", 0), cpus=spec.get("cpus", 1),
                     link=spec.get("link", "-"), norender=bool(spec.get("norender")))
            result["peers"].append(a)
    (out / "result.json").write_text(json.dumps(result, indent=1))
    return result


def summarize(r):
    out = [f"## {r['scenario']} ({r['doc']}) {r['build']} tick {r.get('tick_hz', '?')} Hz, {r['seconds']} s, "
           f"{r['runtime']}: {'PASS' if r['pass'] else 'FAIL: ' + '; '.join(r['problems'])}"]
    out += [f"  note: {n}" for n in r.get("notes", [])]
    names = {f"p{p['player']}": p["name"] for p in r.get("peers", []) if "player" in p}
    for p in r.get("peers", []):
        if "error" in p:
            out.append(f"  {p['name']}: {p['error']}")
            continue
        line = (f"  {p['name']:<8} p{p['player']} {'null' if p['norender'] else 'GL  '} {p['display_hz']:>3} Hz "
                f"link {p['link']:<7} fps {p['fps']:>6} frame p50/p99/max {p['frame_ms_p50']}/"
                f"{p['frame_ms_p99']}/{p['frame_ms_max']} ms sim-rate {p['sim_rate']} "
                f"judder rms/p99 {p['judder_rms_ms']}/{p['judder_p99_ms']} ms frozen {p['frozen_frames']}")
        if "hold_frames" in p:
            line += (f" | holds {p['hold_ms']} ms in {p['hold_episodes']} (longest {p['longest_hold_frames']} frames)"
                     f" buffered p50/max {p['buffered_p50']}/{p['buffered_max']}")
            if "lag_ms_p50" in p:
                line += f" behind host p50/p95/max {p['lag_ms_p50']}/{p['lag_ms_p95']}/{p['lag_ms_max']} ms"
        out.append(line)
        for c, v in p.get("client_inputs", {}).items():
            queued = f", queued p50/p95 {v['queued_ms_p50']}/{v['queued_ms_p95']} ms" if "queued_ms_p50" in v else ""
            out.append(f"      {c} ({names.get(c, '?')}) input: substituted {v['substituted_ms']} ms, coalesced away "
                       f"{v['coalesced_away_ms']} ms, target depth p50/max {v['depth_ms_p50']}/{v['depth_ms_max']} ms{queued}")
    out += [f"  proxy {l}" for l in r.get("proxy", [])]
    return "\n".join(out)


def compare(paths):
    """Means over repeats, per scenario and build: each client by its link and display, and
    the host's view of that client's input queue."""
    rows = {}
    for path in paths:
        r = json.loads(Path(path).read_text())
        key = (r["scenario"], r["build"])
        entry = rows.setdefault(key, {"runs": 0, "pass": 0, "clients": {}, "inputs": {}})
        entry["runs"] += 1
        entry["pass"] += r["pass"]
        peers = [p for p in r.get("peers", []) if "error" not in p]
        for p in peers:                                      # results from before names lost their prefix
            p["name"] = p["name"].removeprefix("netlab-")
        by_player = {f"p{p['player']}": p for p in peers}
        for p in peers:
            if "hold_ms" in p:
                entry["clients"].setdefault(p["name"], []).append(p)
            for c, v in p.get("client_inputs", {}).items():
                who = by_player.get(c, {}).get("name", c)
                entry["inputs"].setdefault(who, []).append(v)

    def m(values):
        values = [v for v in values if v == v]
        return round(statistics.mean(values), 1) if values else "-"

    lines = []
    for (scenario, build), e in sorted(rows.items()):
        lines.append(f"\n## {scenario} {build}: {e['pass']}/{e['runs']} pass")
        for name, ps in sorted(e["clients"].items()):
            lines.append(f"  {name:<8} {ps[0]['display_hz']:>3} Hz {ps[0]['link']:<7}: holds {m([p['hold_ms'] for p in ps])} ms "
                         f"in {m([p['hold_episodes'] for p in ps])}, behind host p50 {m([p.get('lag_ms_p50', float('nan')) for p in ps])} "
                         f"p95 {m([p.get('lag_ms_p95', float('nan')) for p in ps])} ms, judder rms "
                         f"{m([p['judder_rms_ms'] for p in ps])} ms, fps {m([p['fps'] for p in ps])}")
        for name, vs in sorted(e["inputs"].items()):
            lines.append(f"  host <- {name:<10}: substituted {m([v['substituted_ms'] for v in vs])} ms, target depth p50 "
                         f"{m([v['depth_ms_p50'] for v in vs])} ms (second half {m([v.get('second_half_depth_ms_p50', float('nan')) for v in vs])}), "
                         f"max {m([v['depth_ms_max'] for v in vs])} ms, queued p50 {m([v.get('queued_ms_p50', float('nan')) for v in vs])} ms")
    return "\n".join(lines)


# ---------------------------------------------------------------- image, build

def build_image(rt, base):
    if not rt.container:
        sys.exit("the image is for --runtime podman or docker")
    cmd = [rt.name, "build", "-t", IMAGE, "-f", str(TOOLS / "Containerfile")]
    if base:
        cmd += ["--build-arg", f"BASE={base}"]
    if subprocess.run(cmd + [str(TOOLS)]).returncode != 0:
        sys.exit("building the image failed")


def build_game(rt, build, jobs):
    q = shlex.quote
    script = (f"cmake -S {q(str(TREE))} -B {q(str(build))} -DCMR_NETLAB=ON -DCMAKE_BUILD_TYPE=RelWithDebInfo"
              f" -DBUILD_TESTING=OFF && cmake --build {q(str(build))} --target CroMagRally --parallel {int(jobs)}")
    if not rt.container:
        if subprocess.run(["sh", "-c", script]).returncode != 0:
            sys.exit("the build failed")
        return
    # Build in the image the peers run in, so the binary matches its libraries. A build
    # directory outside the tree is mounted too, or the build would vanish with the container.
    cmd = [rt.name, "run", "--rm", "--security-opt", "label=disable", "-v", f"{TREE}:{TREE}", "-w", str(TREE)]
    if not build.is_relative_to(TREE):
        build.mkdir(parents=True, exist_ok=True)
        cmd += ["-v", f"{build}:{build}"]
    if rt.name == "docker":
        cmd += ["--user", f"{os.getuid()}:{os.getgid()}"]  # rootless Podman maps root to you already
    if subprocess.run(cmd + [IMAGE, "sh", "-c", script]).returncode != 0:
        sys.exit("the build failed")


def default_runtime():
    for name in ("podman", "docker"):
        if shutil.which(name):
            return name
    return "none"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=["image", "build", "run", "list", "compare"])
    ap.add_argument("args", nargs="*", help="scenarios (run) or result.json files (compare)")
    ap.add_argument("--runtime", choices=["podman", "docker", "none"], default=None)
    ap.add_argument("--build", default="build-netlab", help="build directory (relative to the source tree)")
    ap.add_argument("--seconds", type=float, default=30, help="race length")
    ap.add_argument("--tick-hz", type=int, default=60, help="sim frames per second, for the race length")
    ap.add_argument("--repeat", type=int, default=1)
    ap.add_argument("--out", default="netlab-out", help="results directory")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 2)
    ap.add_argument("--timing", help="run: a JSON file of each peer's timing, {label: {\"vblank\": ms, "
                                     "\"start\": ms}}, on a grid shared by the run's peers (see README)")
    ap.add_argument("--grace", type=int, help="run: the host's grace re-poll count, for experiments")
    ap.add_argument("--parked", action="store_true",
                    help="run: leave the cars at the line, as every run did before driven cars (see README)")
    ap.add_argument("--peer-env", action="append", default=[], metavar="VAR=VALUE",
                    help="run: set VAR=VALUE for every game peer, e.g. a build's own A/B switch (repeatable)")
    ap.add_argument("--base", help="the image's base (image): another Ubuntu 24.04 source, "
                                   "e.g. mirror.gcr.io/library/ubuntu:24.04")
    a = ap.parse_args()

    if a.command == "list":
        for name, sc in SCENARIOS.items():
            print(f"{name:<12} {sc['doc']}")
        for name, link in LINKS.items():
            print(f"link {name:<8} {link}")
        return 0
    if a.command == "compare":
        print(compare([p for pattern in a.args for p in sorted(glob.glob(pattern))]))
        return 0

    rt = Runtime(a.runtime or default_runtime())
    build = (TREE / a.build).resolve()
    if not build.is_relative_to(TREE):
        rt.mounts.append(build)
    if a.command == "image":
        build_image(rt, a.base)
        return 0
    if a.command == "build":
        build_game(rt, build, a.jobs)
        return 0

    unknown = [s for s in a.args if s not in SCENARIOS]
    if not a.args or unknown:
        sys.exit(f"name scenarios to run ({', '.join(SCENARIOS)}); unknown: {unknown}")
    if rt.container:
        rt.ensure_network()
    out_root = Path(a.out).resolve()
    timing = json.loads(Path(a.timing).read_text()) if a.timing else None
    bad = [kv for kv in a.peer_env if "=" not in kv or not kv.split("=", 1)[0]]
    if bad:
        sys.exit(f"--peer-env takes VAR=VALUE: {bad}")
    peer_env = dict(kv.split("=", 1) for kv in a.peer_env)
    failed = 0
    for rep in range(1, a.repeat + 1):
        for scenario in a.args:
            tag = f"{scenario}-{build_tag(build)}" + (f"-{rep}" if a.repeat > 1 else "")
            with claim(out_root / tag):
                r = run(rt, scenario, build, a.seconds, a.tick_hz, out_root / tag, timing, a.grace,
                        a.parked, peer_env)
            print(summarize(r), flush=True)
            failed += not r["pass"]
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
