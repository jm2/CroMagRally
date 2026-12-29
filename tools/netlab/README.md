# Network test bed

`netlab.py` races a host and up to five LAN clients on one Linux machine. Each peer:

- runs on its own CPU;
- shows an emulated vsync'd display, at its own refresh rate;
- sends every client's TCP link through an impairment proxy: WiFi-like jitter and stalls, or a lossy VPN.

The harness then checks the race was correct and measures how it played.

Use it to see how a netcode change behaves on links and displays you don't have on your desk, and to compare two builds under the same conditions.

## Quick start

```sh
# Podman (rootless works; see below). With Docker, add --runtime docker.
python3 tools/netlab/netlab.py image                 # once: build the image
python3 tools/netlab/netlab.py build                 # build-netlab/, with -DCMR_NETLAB=ON
python3 tools/netlab/netlab.py run mixed-wifi vpn --repeat 2

# No container runtime: plain processes on loopback, pinned with taskset
python3 tools/netlab/netlab.py build --runtime none
python3 tools/netlab/netlab.py run lan-quick --runtime none
```

`netlab.py list` shows the scenarios and link profiles.

The image is Ubuntu 24.04. If Docker Hub's anonymous pull limit gets in the way, give the same image from a mirror:

```sh
python3 tools/netlab/netlab.py image --base mirror.gcr.io/library/ubuntu:24.04
```

Each run writes these files to `netlab-out/<scenario>-<build>[-<repeat>]/`:
- `result.json`;
- every peer's log and frame trace;
- the proxy's configuration.

`<build>` is the build directory's name. One that isn't directly in the source tree, deeper in it or outside it, also gets a hash of its full path, so two builds don't share a directory.

To set two builds side by side:

```sh
python3 tools/netlab/netlab.py run links-60 --build build-before --repeat 3
python3 tools/netlab/netlab.py run links-60 --build build-after --repeat 3
python3 tools/netlab/netlab.py compare 'netlab-out/links-60-*/result.json'
```

**Cars race.** By default the host fills the empty seats with CPU cars and the AI drives every human seat on every peer, so the cars race the track with a real race's CPU load and terrain streaming (`--smoke-cpu-fill`, `CMR_NETLAB_AUTOPILOT`). `--parked` leaves them at the line with nobody at the controls. Every run before this option had parked cars (see the [caveat](#parked-cars-before-2026-12-29)).

**A build's own switches.** `--peer-env VAR=VALUE` (repeatable) sets an environment variable on every game peer, for a build's A/B switch.

That compares runs whose peers started at unrelated moments. Where each client's frames fall against the host's matters a lot for its freezes, so for a verdict on a change use [paired experiments](#paired-experiments) instead.

## What a run checks, and what it measures

**Checks.** The exit code reflects these alone:
- every peer exits cleanly, with no desync or fatal error in its output;
- all peers race the same grid for the same number of frames;
- the host sees every client leave.

These are the checks `Tests/NetworkSmokeTests.py` makes, now with impaired links and mismatched displays.

**Measures.** These are reported, never gated on, because timings depend on the machine.

For every peer:
- frame rate and frame times;
- the sim rate;
- *judder*: how far each frame's advance in sim time differs from its advance in wall time;
- frozen frames.

For a client:
- **holds**: frames that wanted a host frame and had none (a freeze);
- the host frames it had buffered;
- how far it ran **behind the host**, frame by frame. Every process and container on a machine shares one `CLOCK_MONOTONIC`, so the traces line up.

For the host, about each client:
- how long it had to **substitute** that client's input (the queue ran dry);
- how much input it coalesced away;
- the client's **target input depth**: the queue length the host coalesces that client's inputs down to;
- how many of its inputs were actually **queued** when the host took one. The input it took had waited about one frame less than that, or about the target depth when the host coalesced (more than one input above the target depth queued): the input lag the host added for that client.

## How it works

`-DCMR_NETLAB=ON` compiles in a few hooks (`Source/System/NetLab.c`). Environment variables drive them:

| Variable | Effect |
|---|---|
| `CMR_NETLAB_TRACE=path` | A line per rendered race frame. The format is at the top of `NetLab.c`. |
| `CMR_NETLAB_HZ=rate` | After each buffer swap, wait for the next vblank boundary of a display at that rate, as FIFO vsync does. The game also reports that rate as its monitor's, so the lobby negotiates the race's frame rate from it. |
| `CMR_NETLAB_NORENDER=1` | Race frames swap without drawing. Without a GPU, llvmpipe can't hold high refresh rates; this lets the display rate be exact. Leave it off a peer to model a weak GPU. |
| `CMR_NETLAB_EPOCH_NS=t` with `CMR_NETLAB_VBLANK_OFFSET_MS=ms` and `CMR_NETLAB_START_OFFSET_MS=ms` | A `CLOCK_MONOTONIC` instant the run's peers share. The emulated display's vblanks fall `ms` after it, and each race loop waits for the next instant `ms` + k/60 s after it. `netlab.py run --timing` sets these, so a run can repeat the peers' relative timing exactly. |
| `CMR_NETLAB_WIFI=0\|1` | What `Net_GetConnectionHint` reports. The lab's links all look wired to the OS, so `netlab.py` reports the link the scenario models: a WiFi or bad-WiFi client seeds the host's input depth as a real WiFi one would. A scenario's client can override it with `hint`. |
| `CMR_NETLAB_GRACE=n` | The host's grace re-poll count, in place of `GRACE_RETRIES` (`netlab.py run --grace`). For experiments. |
| `CMR_NETLAB_AUTOPILOT=1` | The AI drives every human seat. Set on every peer alike (as `netlab.py run` does unless `--parked`), it keeps them in step: the AI reads only simulation state. |

With `CMR_NETLAB_NORENDER`, the hooks also count the start light down, once a frame, as the infobar's draw would. Its going green is what releases the cars, so without this they never leave the line. Traces carry each car's position after every simulation step (`P` lines) and the frame each peer's light went green (`L`), for measuring what the cars did.

In any other build, the hooks are empty inline functions. The option is Linux-only (CMake stops with an error elsewhere): the traces line up by `CLOCK_MONOTONIC`, which every process on one Linux machine shares. The scripts need Python 3.9 or later.

**The proxy.** `wanproxy.py` is a user-space TCP proxy with seeded, time-based impairments. Kernel `netem` needs root and a kernel built with `sch_netem`, which container and CI kernels often lack. The proxy runs the same rootless, in Docker, or with no runtime.

It terminates TCP, so a lost segment shows up as the retransmit's delay. That is what the game sees over TCP.

**Container runtimes (`podman`, `docker`).** Each peer runs in its own container on a bridge network (`cmrlab`), so each has its own network stack. Container names carry a hash of the run's output directory, so runs into different directories can overlap. A run locks its directory: a second run into the same one stops with an error instead of removing the first one's containers. The containers get:
- the source tree, mounted read-only at its own path (and the build directory, if it is outside the tree);
- the run's output directory, mounted at its own path;
- `--cpuset-cpus`, and `--cpus` for the scenarios that model a slow CPU.

**No runtime (`--runtime none`).** Peers are processes on 127.0.0.1, on free ports (picked together, so no two collide), pinned with `taskset`. Two limits:
- there are no separate network stacks;
- CPU quotas aren't applied (the `weak-client` scenario's slow CPU).

Everything else is the same. This is the mode for CI.

**CPUs.** Scenarios name CPUs 0–3, as indexes into the CPUs the harness may use, wrapping. Four cores give each peer one to itself, sharing as the scenario says. On fewer cores the results still check correctness, but the timings mean less.

## Paired experiments

A client freezes when host frames land just after it looks for one. Where that falls is set by when each peer's display and race loop happened to start, and it barely moves during a race. So two runs of the same build can differ by seconds of freezing, and a comparison of unpaired runs mostly measures that lottery.

`paired.py` takes it out. For each scenario and rep it draws each peer's vblank offset and race-start offset once, from a seeded RNG, and races every build ("arm") with those offsets, in shuffled order. A pair of races then differs only in its code and in what the draws can't hold still, and the statistics resample pairs.

What they can't hold still: a peer that finishes loading a 60 Hz frame later than in its pair starts its race a frame later (race starts keep to a 60 Hz grid), and on a display that isn't a multiple of 60 Hz that frame lands at another point of the display's refresh: 2.8 ms off on 144 Hz. Long simulation frames early in a race move the host's phase in the same way. So identical builds in the same draw can settle a little apart (the host by a median 1.2 ms in [the December report](reports/2026-12-netplay.md)). That noise is in each pair's difference, and the resampling carries it into the CIs, but it isn't the code's doing.

Run a series and compare its arms:

```sh
python3 tools/netlab/paired.py run out/series --reps 10 --seed 2027 \
    --scenarios uniform-60,links-60,mixed-lan,vpn \
    --arm before=/src/master/build-netlab --arm after=/src/branch/build-netlab
python3 tools/netlab/paired.py stats out/series after/before    # freeze ratio, judder, lag: 95% CIs
python3 tools/netlab/paired.py phase out/series after/before    # where the host's frames settle
```

- **Arms** are `NAME=BUILD[,tick-hz=N][,grace=N][,env=VAR:VALUE]...`; every build directory needs its own `-DCMR_NETLAB=ON` build. An arm's options pass through to `netlab.py run` (`env` as `--peer-env`), so one build can be two arms that differ only in a switch. `--parked` applies to every race.
- **Resuming:** results go to `out/series/repN/ARM/`, and a race already there is skipped, so an interrupted series picks up where it stopped. While `out/series/PAUSE` exists, it waits between races, to free the CPUs without spoiling a race's timing.
- **The timing draws** depend only on `--seed`, `--reps` and the `--scenarios` list in its order, not on the arms: an arm added later gets the same timings as the rest.
- **Confidence intervals** resample whole races within each scenario. Clients in one race share the host's timing, so they're not independent samples.

Two offline replays read the traces' input lines (format at the top of `NetLab.c`). Each needs no extra races, and each is exact: it reproduces every recorded decision.

- **`hostreplay.py`**: the host's per-client input handling, under the depth rule before #54 (`per-frame`) or with it (`per-underrun`). A client's uplink runs on its own clock, so its arrivals are the same whichever rule the host runs. `check` replays each run through its own build's rule, and must match. `compare` replays every 60 Hz run through both rules and reports input delay, substitutions and depth. `synth` runs synthetic uplinks (long, periodic and random stalls, heavy jitter, clock drift) through both.
- **`clientreplay.py`**: a client's playout, playing every arrived frame (`play-all`, before the playout reserve) or with the reserve. It reconstructs the arrivals at each look from a play-all recording, checks that play-all reproduces the recorded freezes frame for frame, and replays the reserve on the same arrivals. `--pair A/B` gives the paired freeze ratio both as recorded and as it would be with the reserve on both.

```sh
python3 tools/netlab/hostreplay.py check out/series --logic before=per-frame --logic after=per-underrun
python3 tools/netlab/hostreplay.py compare out/series --logic before=per-frame --logic after=per-underrun
python3 tools/netlab/clientreplay.py out/series --arms before,after --pair after/before
```

The scripts use only Python's standard library. [`reports/2026-12-netplay.md`](reports/2026-12-netplay.md) is a series run this way, with the criteria set before it ran and the commands that reproduce its numbers.

## Parked cars before 2026-12-29

Until driven cars, no car moved in a lab race. With `CMR_NETLAB_NORENDER` the race draw is skipped, and with it the infobar's start-light countdown, so the light never went green; nobody was at the controls either. That covers every run before then, including the [December report](reports/2026-12-netplay.md).

Network timing barely depends on it. #56's reserve, re-run with cars driven on the December series' exact timings (seed 2027, 5 reps), held as often as it had parked: ×1.01 (95% CI 0.99–1.04) on WiFi, ×1.00 on bad WiFi and VPN. CPU-bound scenarios moved more: `weak-host` held 26% more (564 vs 446 ms per client-race), which made LAN ×1.23 (1.12–1.38) overall. So the December lab's absolute numbers for CPU-bound scenarios are optimistic.

A comparison across series, like this one, also carries whatever else changed between them. A later series on the same timings, with this test bed's build, saw the weak host's frame p99 rise from 21 to 31 ms over this one. Its start lights went green a few frames apart, so these were different races, and the machine is shared. Neither trace volume nor the driving explains it. Only pairs within one series measure code; across series, trust the network-bound links and not the CPU-bound scenarios.

## Rootless Podman

**CPU pinning needs delegated cgroup controllers.** Under rootless Podman, `--cpuset-cpus` and `--cpus` work only if systemd delegates the `cpuset` and `cpu` controllers to your user. Most distributions delegate `cpu` but not `cpuset`. Check:

```sh
podman info --format '{{.Host.CgroupControllers}}'
```

To add the missing controllers (cgroup v2, then log in again):

```sh
sudo mkdir -p /etc/systemd/system/user@.service.d
printf '[Service]\nDelegate=cpu cpuset io memory pids\n' |
  sudo tee /etc/systemd/system/user@.service.d/delegate.conf
sudo systemctl daemon-reload
```

Without them, the harness still runs: it notes in the results that peers weren't pinned or quotas were ignored. On a cgroup v1 system, rootless Podman gets no controllers at all, and the same notes appear.

**Networking needs `/dev/net/tun`.** Rootless containers reach their bridge network through slirp4netns or pasta, which need `/dev/net/tun`. Desktop distributions provide it. In a locked-down container it may be missing or root-only; use `--runtime none` there.

**SELinux.** Containers start with `--security-opt label=disable`. That way the source tree is never relabeled: `:Z` would relabel it privately for one container and lock the others out. `:z` would change its labels for good. The lab containers only run the game and the proxy from your own tree.

**Networking.** The bridge network uses Podman's default backend (netavark with aardvark-dns, in Podman 4 and later). Peers reach each other by address, which the harness looks up.

**Building.** Rootless Podman maps the container's root to your user, so `netlab.py build` leaves `build-netlab/` owned by you. With Docker, it passes `--user` for the same result.

## In CI

Use `--runtime none` and gate on the exit code: correctness only. Keep the timings as an artifact. On a shared runner they show trends, not pass or fail.

```yaml
  netlab:
    runs-on: ubuntu-24.04
    timeout-minutes: 20
    steps:
      - uses: actions/checkout@v4
        with: {submodules: recursive}
      - run: |
          sudo apt-get update
          sudo apt-get install -y libasound2-dev libpulse-dev libx11-dev libxext-dev libxrandr-dev \
            libxcursor-dev libxfixes-dev libxi-dev libxss-dev libxtst-dev libxkbcommon-dev libdrm-dev \
            libgbm-dev libgl1-mesa-dev libgles2-mesa-dev libegl1-mesa-dev libegl-mesa0 \
            libgl1-mesa-dri libdbus-1-dev libudev-dev libwayland-dev
      - run: python3 tools/netlab/netlab.py build --runtime none
      - run: python3 tools/netlab/netlab.py run lan-quick links-60 --runtime none --seconds 20
      - if: always()
        uses: actions/upload-artifact@v4
        with: {name: netlab, path: netlab-out}
```
