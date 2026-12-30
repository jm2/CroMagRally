#!/usr/bin/env python3
"""TCP impairment proxy for the network test bed (netlab.py starts it).

usage: wanproxy.py CONFIG.json

CONFIG is a list of links: {"listen": port, "bind": address, "target": [host, port],
"seed": n, "up": profile, "down": profile}. "up" is client->host, "down" host->client,
"bind" defaults to every address. A profile:
  base_ms     one-way delay added to every chunk
  jitter_ms   sigma of a half-normal extra delay, redrawn every 4 ms of wall time
  spike_hz    rate of WiFi-style stalls (a Poisson process in time): the link delivers
              nothing for spike_ms [lo, hi], not even what was already in flight, then
              everything queued at once
  loss_p      chance per chunk (each read the proxy makes, about one game message) of a lost
              segment: delivery waits for the retransmit, fast retransmit (rtt_ms + 20..40 ms)
              or, 1 time in 10, an RTO (200..260 ms)
  rtt_ms      round trip used for the retransmit estimate
Jitter and stalls are drawn in wall time, so a link delays a 60 and a 120 packet/s stream
alike. Loss is drawn per chunk, as a real link loses segments: a 120 packet/s stream sees
about twice as many losses per second as a 60 packet/s one, each costing the same delay.
TCP delivers in order, so a delayed chunk holds every chunk behind it.
Prints one stats line per direction when a connection closes.

It works in user space on purpose: kernel netem needs root and a kernel built with it
(container and CI kernels often lack sch_netem), and a proxy runs the same under rootless
Podman, Docker or no container runtime at all. It terminates TCP, so a loss shows up as
the retransmit's delay, as the game sees it over TCP, not as a lost segment on the wire.
"""

import asyncio
import json
import random
import socket
import sys


class Direction:
    def __init__(self, name, profile, rng, start):
        self.name = name
        self.p = profile or {}
        self.rng = rng
        self.seed = rng.random()
        self.spike_rng = random.Random(rng.random())   # stalls: identical whatever the packet rate
        self.start = start
        self.block_until = 0.0
        hz = self.p.get("spike_hz", 0.0)
        self.next_spike = start + (self.spike_rng.expovariate(hz) if hz else float("inf"))
        self.last_release = 0.0
        self.chunks = 0
        self.bytes = 0
        self.delays = []
        self.spikes = 0
        self.losses = 0

    def advance_stalls(self, now):
        """Schedule the stalls that began by now: block_until is when the latest one ends."""
        p = self.p
        while now >= self.next_spike:
            lo, hi = p.get("spike_ms", [80, 200])
            self.block_until = max(self.block_until, self.next_spike + self.spike_rng.uniform(lo, hi) / 1000.0)
            self.next_spike += self.spike_rng.expovariate(p["spike_hz"])
            self.spikes += 1

    def release_time(self, now):
        """When a chunk read at now may be delivered, unless a later stall holds it."""
        p, r = self.p, self.rng
        self.advance_stalls(now)
        slot = int((now - self.start) / 0.004)
        # A str seed goes through SHA-512: the same draws on any Python, whatever PYTHONHASHSEED.
        jitter = abs(random.Random(f"{self.seed!r}:{slot}").gauss(0.0, p.get("jitter_ms", 0.0)))
        d = p.get("base_ms", 0.0) + jitter
        if p.get("loss_p", 0.0) and r.random() < p["loss_p"]:
            self.losses += 1
            if r.random() < 0.1:
                d += r.uniform(200, 260)
            else:
                d += p.get("rtt_ms", 2 * p.get("base_ms", 0.0)) + r.uniform(20, 40)
        release = now + d / 1000.0
        if now < self.block_until:
            release = max(release, self.block_until)
        return release

    def stats(self):
        if not self.delays:
            return f"{self.name}: no data"
        ds = sorted(self.delays)
        q = lambda f: ds[min(len(ds) - 1, int(f * len(ds)))] * 1000
        return (f"{self.name}: {self.chunks} chunks {self.bytes} B, latency p50 {q(0.5):.1f} "
                f"p95 {q(0.95):.1f} p99 {q(0.99):.1f} max {ds[-1] * 1000:.1f} ms, "
                f"{self.spikes} spikes, {self.losses} losses")


def nodelay(writer):
    sock = writer.get_extra_info("socket")
    if sock is not None:
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)


async def pump(reader, writer, direction, source):
    """Copy reader to writer, delayed as direction says. source is the writer of reader's
    own connection: when the far end has gone, closing it ends the read below too."""
    loop = asyncio.get_running_loop()
    queue = asyncio.Queue()

    async def sender():
        try:
            while True:
                item = await queue.get()
                if item is None:
                    break
                release, sent, data = item
                while True:                                # a stall that began since the read holds it too
                    wait = release - loop.time()
                    if wait > 0:
                        await asyncio.sleep(wait)
                    now = loop.time()
                    direction.advance_stalls(now)
                    if now >= direction.block_until:
                        break
                    release = direction.block_until
                writer.write(data)
                await writer.drain()
                direction.delays.append(loop.time() - sent)
        except (ConnectionError, OSError):
            source.close()                                 # nobody to deliver to: stop reading
        finally:
            writer.close()

    task = asyncio.create_task(sender())
    try:
        while True:
            data = await reader.read(65536)
            if not data:
                break
            now = loop.time()
            release = max(direction.last_release, direction.release_time(now))  # in order
            direction.last_release = release
            direction.chunks += 1
            direction.bytes += len(data)
            queue.put_nowait((release, now, data))
    except (ConnectionError, OSError):
        pass
    queue.put_nowait(None)
    await task


def make_handler(link, counter):
    async def handle(client_reader, client_writer):
        counter[0] += 1
        n = counter[0]
        rng = random.Random(link.get("seed", 1) * 1000 + n)
        try:
            host_reader, host_writer = await asyncio.open_connection(*link["target"])
        except OSError as e:
            print(f"link {link['listen']}#{n}: connect failed: {e}", flush=True)
            client_writer.close()
            return
        nodelay(client_writer)
        nodelay(host_writer)
        start = asyncio.get_running_loop().time()
        up = Direction(f"link {link['listen']}#{n} up", link.get("up"), random.Random(rng.random()), start)
        down = Direction(f"link {link['listen']}#{n} down", link.get("down"), random.Random(rng.random()), start)
        await asyncio.gather(pump(client_reader, host_writer, up, client_writer),
                             pump(host_reader, client_writer, down, host_writer))
        print(up.stats(), flush=True)
        print(down.stats(), flush=True)
    return handle


async def main(config):
    servers = []
    for link in config:
        server = await asyncio.start_server(make_handler(link, [0]), link.get("bind", "0.0.0.0"),
                                            link["listen"])
        servers.append(server)
    print("PROXY READY", flush=True)
    await asyncio.gather(*(s.serve_forever() for s in servers))


if __name__ == "__main__":
    with open(sys.argv[1]) as f:
        asyncio.run(main(json.load(f)))
