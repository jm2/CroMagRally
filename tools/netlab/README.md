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
