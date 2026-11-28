# Online play

NBA Showtime can be played online with delay-based lockstep: every machine runs the whole game,
and only the cabinet inputs travel over the network. This works because the recompiled game is
**deterministic**: machines that start from the same state and get the same inputs stay in the
same state. This page covers how to play, how it works, the tools that check determinism, and
what has been measured.

## Playing online
One player hosts, the others join. From the in-game menu (Esc → Online), or from the command line:
```bash
nbashowtime --host                          # host on UDP port 7650, wait for one other machine
nbashowtime --join 203.0.113.7              # join it (default port 7650; or HOST:PORT)
```
| option | meaning |
|---|---|
| `--host [PORT]` | host a game (UDP, default 7650) |
| `--join HOST[:PORT]` | join one |
| `--guests N` | host: how many machines to wait for (1-3, default 1) |
| `--slot N` | cabinet player slot you want (1-4; default: the host gets 1, guests the first free one) |
| `--players N` | controllers on this machine that play (couch players; default 1) |
| `--delay N` | input delay in vblanks (default: from the ping) |
| `--name NAME` | the name the others see |
| `--bring NAME[:PIN]` | bring one of your saved player records (repeat per local player) |

- **Connecting:** the host's UDP port must be reachable: on the same network, over a VPN such as
  Tailscale or ZeroTier, or with the port forwarded on the host's router. There is no lobby or
  NAT punch-through server yet.
- **Your settings:** each player keeps their own window, aspect ratio, render scale, volume and
  controls. The host's operator adjustments (game time, difficulty and so on) and DIP switches
  (free play, 2 or 4 players) apply to everyone.
- **Input delay:** chosen from the ping when the game starts, as `ceil((ping + 6 ms) / 17.5 ms)`
  vblanks: 1 on a LAN, 3 at about 40 ms, 6 at about 90 ms. Lower it with `--delay` if the
  connection is steady; if it is too low the game pauses briefly whenever an input is late.
- **Pausing:** opening the menu pauses everyone, with "Paused by NAME" on the others' screens.
  Settings that need a restart (DIP switches) apply after the online game.
- **Disconnects:** if a machine stops answering for 8 seconds it is dropped. Its players stand
  still, and the others carry on. If the host goes, each guest carries on offline.
- **Saved data:** an online game starts from the boot state, so nothing from anyone's save is used
  except the host's adjustments and the records players bring, and nothing is saved, except the
  records you brought (below).

### Bringing your player record
`--bring ALICE` (or `ALICE:1234` when several records share the initials) looks the record up in
your own save, and every machine adds it to the game's player records for this session. Enter
your initials with **PIN 0000** in the game: the real PIN never leaves your machine, and the
others see you type 0000. When you quit, the record's new stats, wins and created-player progress
are copied back into your own save, with your real PIN. `tools/records/nbarecords.py list` shows
the records in a save.

## How it works
- **Inputs:** each vblank, a machine reads its controls and stores them for vblank N + D. Each
  cabinet player is 16 bits: stick position, A, B, Turbo, Start, Coin (`input_player_get` in
  `src/host/input.c`). Service, test and volume buttons are not sent.
- **Star topology:** guests send their inputs to the host. The host merges all players' inputs for
  a vblank as soon as it has them and sends the merged frames to every guest. Every machine runs
  vblank N only once it has merged frame N (`netplay_frame`, called from `on_vblank` in
  `src/host/main.c`). The waiting machine keeps its window alive, and pacing (`pace`) catches up
  after a short wait.
- **Packets** (`src/host/netplay.c`): every packet repeats all frames the other side hasn't
  acknowledged, up to 40, so a lost packet costs nothing once the next one arrives. Pings measure
  the round trip every half second.
- **Session start:** before the game runs, the host waits for everyone, measures the ping, and
  sends the session:
  - the game clock (`nvram_set_clock`) and DIP switches;
  - the culling aspect ratio (below);
  - the input delay;
  - the player slots and names;
  - its operator adjustments and everyone's player records.

  Every machine builds the same CMOS image from the disk's factory copy plus the adjustments and
  records (`build_session_cmos`, `src/host/cmos_image.c`), writes it to the emulated disk, and
  boots.
- **Same game:** peers must have the same boot snapshot, factory CMOS image, game code revision
  and protocol version (a hash of them, checked on join).
- **Desync check:** every 120 vblanks each machine hashes main RAM; guests send theirs to the host
  and the host sends its own to the guests. A mismatch prints "DESYNC" and shows in the window
  title. Nothing recovers from it.
- **Testing:** `NBA_NET_LAG=ms` delays every packet sent and `NBA_NET_DROP=percent` drops that
  share.

### The culling aspect ratio
The widescreen patches (`runtime/src/widescreen.c`) widen the game's own visibility tests. That
changes how much work the game does per frame. Virtual time follows the instructions executed, so
two machines culling differently drift apart, even with identical inputs. The engine therefore
keeps two aspect ratios:
- the **view**, which is each player's own;
- the **culling ratio** (`H.cull_aspect`), which the game's patches use. Online it is the widest
  of all players' views. Recordings store it.

A narrower view just draws a little geometry outside the screen, which the GPU drops.

## Recording, replaying and hashing
```
nbashowtime --record FILE     # record every vblank's inputs (online too: everyone's)
nbashowtime --replay FILE     # play them back instead of the controls; quits at the end
nbashowtime --hash-log FILE [--hash-every N]   # one line of state hashes per vblank
nbashowtime --clock T         # fixed game clock from T (seconds since 1970, UTC)
```
- **Inputs:** a recording holds one `InputFrame` per emulated vblank (`src/host/input.h`): the
  SYSTEM, IN1 and IN2 ports and the four 49-way sticks, 10 bytes.
- **Starting conditions:** the header (`src/host/replay.c`) stores the game clock, the DIP
  switches, the culling aspect ratio, the game code revision and hashes of the NVRAM and disk
  overlay. A replay applies the clock, DIP switches and culling ratio, and the view can be anything.
  It warns when the saved data or code revision differ, since playback would then go differently.
  Record and replay with `--no-save`, or from the same copy of a save folder. An online recording
  replays offline with `--no-save` when nobody brought records or adjustments.
- **Fixed clock:** the game reads a real-time clock (`runtime/src/nvram.c`). Normally that is the
  host's local time. When recording, replaying, online or with `--clock`, it starts at a fixed
  value and advances with game time, shown as UTC.
- **Hash log columns:** vblank number, virtual cycles, then 64-bit hashes of main RAM, Banshee
  VRAM, the sound board (memories and timing), NVRAM (without the clock bytes) and the disk
  overlay. `cmp` or `diff` two logs; the first differing line shows where two runs went apart
  and which part of the machine changed first.

A check, run from the repository root:
```bash
NBA_PRESS=0:4:900:910 ./build-clang/nbashowtime --hidden --no-sound --unthrottled --no-save \
  --aspect 4:3 --frames 9000 --record a.rec --hash-log a.hash
./build-clang/nbashowtime --hidden --no-sound --unthrottled --no-save --frames 9000 \
  --replay a.rec --hash-log b.hash
cmp a.hash b.hash
```
Two local machines (start the host first; `NBA_PRESS` scripts each machine's own player):
```bash
./build-clang/nbashowtime --hidden --no-sound --unthrottled --frames 6000 --host 7651 --hash-log h.hash &
./build-clang/nbashowtime --hidden --no-sound --unthrottled --frames 6000 --join 127.0.0.1:7651 --hash-log g.hash
cmp h.hash g.hash
```

## What was measured (Linux, x86-64)
- **Replays match live runs.** The same scripted inputs, recorded twice and replayed once, gave
  identical hashes on every vblank over 9,170 vblanks: boot, attract mode, team select and about
  two minutes of a real match. Replays at other window sizes and render scales match too.
- **The hashes catch a changed input:** one press of P1 A at vblank 1200 changes the RAM hash at
  vblank 1201.
- **The culling ratio matters, the view doesn't.** The same inputs culled at 16:9 instead of 4:3
  first differ in virtual cycles at vblank 2492, and by swap 8500 the score is 0–10 instead of
  5–13. With 4:3 culling and a 16:9 view, the replay is identical.
- **gcc and clang builds agree.** Engine and game library from either compiler, in all four
  combinations, replay the 9,170-vblank recording identically. The generated code calls only
  `sqrtf` and `fabsf` from libm (both exact) and is built with `-ffp-contract=off`.
- **Online, two machines stay identical.** A host and a guest on one machine played 6,170
  vblanks into a match, each with its own scripted player and a different view (4:3 and 16:9).
  Their hash logs and recordings were identical, and the recording replayed offline gives the same
  hashes.
- **Lag and loss.** With 40 ms added each way (82 ms round trip) and 10% of packets dropped in
  both directions, the game ran at full speed for 3,000 frames: 0 late frames, delay 6, no desync.
- **Records.** Records brought by both players reach the game's CMOS copy on both machines, and
  the machines stay identical. Writing a changed record back into a save file was checked
  separately with the record tool.

Not yet checked:
- **Windows against Linux builds:** expected to match on x86-64.
- **ARM64 peers (macOS, Android): expected not to match yet.** `recomp_fpu_host_sync` sets the
  rounding mode and flush-to-zero only through MXCSR on x86. ARM64 would need the same through
  FPCR before it can play with x86 machines.
- **The launcher's Zig build** targets the host CPU. Without fast-math or FMA contraction, every
  float operation is exactly rounded, so different instruction sets give the same results.

## Not done yet
- **A lobby server:** room codes, NAT punch-through and a relay, so nobody has to forward a port.
- **Spectators and joining a game in progress:** both need savestates.
- **Savestates:** game processes run on host fibers (`runtime/src/proc.c`), so a savestate must
  include their native stacks. The plan: a fixed pool of fibers at fixed addresses, with
  snapshots taken between vblanks.
- **Rollback:** this needs savestates, and emulation several times faster than real time with
  rendering off. Today gameplay takes about 10–15 ms of a 17.4 ms frame.
