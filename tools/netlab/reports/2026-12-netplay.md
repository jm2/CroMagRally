# Network lab, December 2026: #54, #53 and the client playout reserve against master

A paired series in this test bed, run 2026-12-27 to decide whether #54 regresses LAN or netplay, and whether #53 or a client playout reserve (#56) removes the freezes wired LAN clients get.

- **Series:** 9 scenarios × 10 reps × 4 builds = 360 races of 30 s. Every race passed netlab's checks: no desync, crash or disagreement.
- **Pairing:** within a rep, every build ran each scenario with the same peer timing (`paired.py run`, seed 2027), in shuffled order.
- **Criteria:** written down before the series ran, with amendments timestamped before the data they cover. They're summarized below.

| Arm | Code |
|---|---|
| `base` | master b86b6e8 + this test bed |
| `54` | #54 at 9385320, merged with `base` |
| `53` | #53 at b07bbbe (120 Hz tick), merged with `base` |
| `fix` | `base` + the client playout reserve (#56's 8c84f76) |

Every arm carried the same trace hooks, which are now in this test bed: the timing grid, the input lines, the WiFi connection hint, and the grace re-poll knob. Scenarios: `uniform-60`, `uniform-60-wired`, `links-60`, `lan-quick`, `mixed-lan`, `mixed-wifi`, `weak-client`, `weak-host` and `vpn`.

## Verdicts

| | Verdict |
|---|---|
| #54 alone | **Fails** the wired LAN criterion: client freezes ×1.50 (95% CI 1.00–2.20) end to end, ×1.46 (1.01–2.08) in the replay's window. VPN inconclusive. WiFi and bad WiFi pass. On the host, pooled input delay and its tails improve, but the wired-client part of criterion 2 isn't met to the letter: a few wired client-runs moved 1–2 ms either way (see the note under the criteria). |
| #54 on top of the reserve | **Passes**: ×0.92 (0.81–1.06) on LAN, ×0.99–1.01 on the other links, against master with the reserve. |
| The reserve (`fix`) | **Passes** every criterion: freezes ×0.10 on LAN, ×0.21 WiFi, ×0.51 bad WiFi, ×0.42 VPN. It costs 3.5 ms of lag on LAN and 26–29 ms on jittery links. |
| #53 | **Passes** its criteria. It has the fewest freezes, at +10 ms of lag on LAN, +31 WiFi, +50 bad WiFi and +38 VPN. |

## Criteria, as set before the run

**#54:**
1. No failed race.
2. Host replay:
   - every recording reproduces its own build's decisions;
   - wired clients: input delay within 0.5 ms and no more substitutions, in every client-run;
   - jittery clients: pooled mean input delay no higher, and p99 and max within a frame in at least 95% of client-runs.
3. End to end, per link: the freeze-time ratio's CI upper bound at most 1.25, and a CI wholly above 1 is a regression whatever its size. Judder and lag CI upper bounds at most +2 ms. Host frame p99 within 0.5 ms; sim rate within 0.05.

**#53:**
1. No failed race.
2. Wired freezes at most 10% of master's (CI upper bound).
3. Other links' freeze ratio upper bound at most 1.25, and judder not higher. Lag is its reported cost.

**The reserve:**
1. No failed race.
2. Replay: no client-run freezes more, and it is never more than 2 frames behind.
3. End to end: freeze ratio upper bound at most 1.0 on LAN and 1.25 elsewhere, judder upper bound at most +2 ms, host unchanged.
4. Its measured freezes agree with the replay's prediction.

**Amendments:**
- **From a pilot, before the series:** the series pairs timing. That's because wired-client freezes turned out to be set mostly by where peers' race loops start, which an unpaired series only samples.
- **19:10 UTC, before any analysis:** the `fix` arm was added. Its timing draws are the other arms' (they don't depend on the arm list).

The wired-client part of #54's criterion 2 wasn't met to the letter: in weak-peer scenarios, wired clients have some jitter, and a few client-runs moved 1–2 ms either way. The mean and the tail improved (below).

## End to end

Freeze time per client-race (`paired.py stats`):

| Link (client-runs per arm) | master | #54 | #53 | reserve |
|---|---|---|---|---|
| wired LAN (160) | 260 ms | 389 | 0.3 | 26 |
| WiFi (90) | 2613 | 2543 | 443 | 542 |
| bad WiFi (20) | 8192 | 8733 | 3421 | 4218 |
| VPN (20) | 1950 | 2345 | 849 | 825 |
| lag p50, LAN / WiFi | 9.8 / 15.2 ms | 9.4 / 15.3 | 19.8 / 46.6 | 13.3 / 41.1 |

Against master, paired by timing, 95% CIs from resampling races within each scenario:

| Link | #54 | #53 | reserve |
|---|---|---|---|
| LAN | ×1.50 [1.00, 2.20] | ×0.00 [0.00, 0.00] | ×0.10 [0.08, 0.14] |
| WiFi | ×0.97 [0.82, 1.15] | ×0.17 [0.15, 0.20] | ×0.21 [0.18, 0.24] |
| bad WiFi | ×1.07 [0.99, 1.16] | ×0.42 [0.39, 0.44] | ×0.51 [0.49, 0.55] |
| VPN | ×1.20 [0.92, 1.58] | ×0.44 [0.35, 0.56] | ×0.42 [0.34, 0.53] |

- **#54:** 8.0 more freezes per LAN client-race [+0.2, +17.0]. Judder is within +0.43 ms on every link (all upper bounds below +1.2 ms), lag within ±1 ms, host frame p99 −0.02 ms, and sim rate +0.008 frames/s.
- **The reserve:** judder is lower on every link (−0.8 ms LAN, −3.3 ms WiFi). Lag is +3.5 ms on LAN, +25.9 WiFi, +26.2 bad WiFi and +29.2 VPN. Host frame p99 +0.18 ms [−0.18, +0.54], and sim rate +0.003 frames/s [−0.005, +0.013].
- **#53:** judder is lower on every link.

## Exact replays

**Host input handling** (`hostreplay.py`):
- **Check:** all 870 recorded client-runs of the 60 Hz arms reproduce every decision through their own build's rule, given the recorded baseline recomputes. With modelled recomputes, 859 do; in the other 11, the game's own clock reads move one 4 Hz recompute by a frame, or tip one gap over a frame boundary.
- **Jittery links (390 client-runs), per-frame → per-underrun on identical arrivals:** mean input delay 103.6 → 82.3 ms (WiFi 94.0 → 68.1, VPN 121.2 → 98.6, bad WiFi 128.9 → 129.9). p99 is 29 ms lower and max never worse by a frame, for 19.8 → 25.0 substituted frames per race.
- **Wired (480 client-runs):** mean delay 37.9 → 37.6 ms, p99 −3.1 ms, never a frame worse, and never more substitutions.
- **Synthetic uplinks** (`synth`, 1,680 paired races over 42 patterns): per-underrun is never more than a frame worse at p99 or max.

**Client playout** (`clientreplay.py`):
- **Check:** play-all, replayed on all 580 master and #54 client recordings, reproduces them frame for frame.
- **The reserve on the same arrivals:** freezes ×0.18 on LAN and about ×0.21 on WiFi. No client-run froze more, and none fell more than 2 frames behind. Its mean added lag was 3 ms on LAN and about 21–26 ms on the jittery links.
- **#54 against master, in the replay's window:** LAN ×1.46 [1.01, 2.08], WiFi ×0.97 [0.82, 1.15], bad WiFi ×1.06 [0.99, 1.15], VPN ×1.19 [0.92, 1.54].
- **The same pair with the reserve on both:** LAN ×0.92 [0.81, 1.06], WiFi ×0.99 [0.98, 1.00], bad WiFi ×1.01 [1.00, 1.03], VPN ×1.01 [0.99, 1.02].
- **The `fix` arm's real races against the replay's prediction from the paired master race:** LAN 51.7 against 51.5 ms per race, WiFi 571 against 574, bad WiFi 4440 against 4395, VPN 918 against 919.

## Why #54 freezes LAN clients more

#54 changes only the host's input-depth bookkeeping, and clients see the depth only as telemetry. Its effect on them goes through the host's frame timing.

- **The underlying race:** a client freezes when host frames land just after its look, and where that falls is set at the race start. On master, half of the 160 wired client-races froze not at all. 14 froze for over a second, up to 3.6 s, and runs at 500 ms or more held 79% of the freeze time.
- **Pairing fixes the peers' timing but not the host's settled phase:** master and `fix` run identical host code, yet settle a median 1.3 ms apart in the same draw. Clients that finish loading a few frames late, and long simulation frames, move the host's phase early in the race.
- **#54's bias** (`paired.py phase`, with pairs whose moves differ by under 0.25 ms counted as ties):
  - #54's host phase moves later in the first 5 s more often than master's: 43 pairs against 25, sign test p = 0.038;
  - and more often than `fix`'s: 42 against 22, p = 0.017;
  - master against `fix`: 31 against 35, p = 0.71.
- **Path not found:** I couldn't pin how #54 causes this. Grace waits in the first 5 s (about 27 sleeps per race), late frame starts and frame work are the same in all three builds.
- **Where the excess sits:** mostly in two `mixed-lan` races. In both, the 144 Hz host's phase landed so the 165 Hz client, which looks 12 or 18 ms apart, missed about 400 host frames.

With the reserve, the sensitivity is gone (×0.92 above).

## Reproducing

The replays and statistics run on the series' results directory. The commands below reproduce every number above from the same data. A new series draws the same timings (same seed, reps and scenario order) but races afresh, so its numbers will differ in detail. The raw results (2.7 GB) aren't kept.

```sh
S=uniform-60,uniform-60-wired,links-60,lan-quick,mixed-lan,mixed-wifi,weak-client,weak-host,vpn
python3 tools/netlab/paired.py run out/2026-12 --reps 10 --seed 2027 --scenarios $S --parked \
    --arm base=BASE/build-netlab --arm 54=PR54/build-netlab \
    --arm 53=PR53/build-netlab,tick-hz=120 --arm fix=FIX/build-netlab
python3 tools/netlab/paired.py stats out/2026-12 54/base fix/base 53/base
python3 tools/netlab/paired.py phase out/2026-12 54/base 54/fix base/fix
python3 tools/netlab/hostreplay.py check out/2026-12 --logic base=per-frame --logic 54=per-underrun --logic fix=per-frame
python3 tools/netlab/hostreplay.py compare out/2026-12 --logic base=per-frame --logic 54=per-underrun --logic fix=per-frame
python3 tools/netlab/hostreplay.py synth --seeds 20
python3 tools/netlab/clientreplay.py out/2026-12 --arms base,54 --pair 54/base --predict fix=base
```

## Caveats

- **Lab only:** Podman, emulated vsync, and synthetic links on one 4-CPU machine.
- **Parked cars:** no car moved in these races. The lab skipped the race draw, and with it the start-light countdown that releases the cars (fixed since: see the README's [caveat](../README.md#parked-cars-before-2026-12-29)). Re-run with cars driven on these timings, `fix` held as often on WiFi, bad WiFi and VPN (×1.00–1.01), and 26% more in `weak-host`, which is CPU-bound and is what drifts most between series (the README says how much). The comparisons between arms are of network timing, which barely depends on it; the absolute numbers for CPU-bound scenarios are optimistic.
- **Sample size:** 10 reps; bad WiFi and VPN have 20 client-runs per arm.
- **Interruptions:** a container restart interrupted rep 2, which was re-run whole. A driver bug skipped one race in rep 1; it was fixed, and the race run.
- **A correction:** the replay-window intervals first posted on #54 and #56 resampled client-runs, not races. Clients in one race share its timing, so those intervals were slightly narrow: LAN ×1.47 [1.07, 2.06] is [1.01, 2.11] resampling races, and ×0.93 [0.84, 1.03] is [0.81, 1.07]. No verdict changes.
- **A second correction (2026-12-29):** the client replay counted every held frame as 16.7 ms. A held frame now counts the time since the frame before it, as `netlab.py` does, since frames on a display above 60 Hz are shorter. The phase analysis also took linear medians, so a run whose phase crossed the frame boundary read as a 16 ms move; each window's phase is now a circular median. The figures above are recomputed. #54 alone on LAN goes from ×1.47 [1.01, 2.11] to ×1.46 [1.01, 2.08], and on top of the reserve from ×0.93 [0.81, 1.07] to ×0.92 [0.81, 1.06]. #54's phase bias against master still reads p = 0.038, and against `fix` p = 0.017, where it read 0.004. No verdict changes.
