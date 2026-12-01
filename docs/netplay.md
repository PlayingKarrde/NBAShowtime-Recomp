# Online play

NBA Showtime can be played online with delay-based lockstep: every machine runs the whole game,
and only the cabinet inputs travel over the network. This works because the recompiled game is
**deterministic**: machines that start from the same state and get the same inputs stay in the
same state. This page covers how to play, how it works, the tools that check determinism, and
what has been measured.

## Playing online
One player opens a room, the others join it. In the game: Esc → Online.
- **Create Room** restarts into the waiting room, with a five-letter room code from the lobby
  server built into the game (C, or Y on a gamepad, copies it). The four
  cabinet slots list who has joined, with their ping. Press Enter (A or Start) to start the game
  once everyone is in; Esc (B) closes the room and goes back offline.
- **Join Room** with the code typed in above it. A guest sees the same room and waits for the
  host to start; Esc (B) leaves.
- **Browse Rooms** lists the public rooms waiting for players (with a lobby, for the same game
  build): the host's name, how many machines are in it and its code. Enter (A) joins one. The
  list updates every 3 s. A room is public when its host has **Public Room** on (the default,
  further down the page); with it off, only players given the code can join.
- Up to three other machines can join. One that leaves before the start frees its slot.
- **Connection** (further down the page) picks how games connect:
  - **Built-in Lobby** (the default): the lobby this build was made with, CMake
    `NBA_DEFAULT_LOBBY` (currently `198.84.94.126`; empty for none). Nothing to set up.
  - **Custom Lobby**: your own `nbalobby` at the Lobby Server address shown below it.
  - **Direct (by Address)**: no lobby. Create Room shows this machine's address on its network,
    and the others type it as the Host Address. Over the internet the Host Port must be
    forwarded, or everyone uses a VPN such as Tailscale.
- If the lobby doesn't answer within 8 s, the room says so and shows the host's address on its
  network instead (players on the same network can still join); it keeps asking the lobby.

Or from the command line:
```bash
nbashowtime --host --wait-start             # a room with a code from the built-in lobby
nbashowtime --join KQXRT                    # join it by room code
nbashowtime --lobby off --host              # no lobby: host on UDP port 7650 ...
nbashowtime --lobby off --join 203.0.113.7  # ... and join by address (or HOST:PORT)
```
| option | meaning |
|---|---|
| `--host [PORT]` | host a game (UDP, default 7650) |
| `--join HOST[:PORT]` | join one |
| `--join CODE` | join by room code (needs a lobby) |
| `--lobby HOST[:PORT]` | lobby server for this run (default port 7660; `off` for none). Default: Connection on the Online page (`online_connection` = `lobby`, `custom` with `online_lobby`, or `direct` in settings.ini) |
| `--wait-start` | host: the waiting room above (up to 3 machines, Enter starts); what Create Room uses |
| `--guests N` | host without `--wait-start`: start as soon as this many machines joined (1-3, default 1) |
| `--slot N` | cabinet player slot you want (1-4; default: the host gets 1, guests the first free one) |
| `--players N` | controllers on this machine that play (couch players; default 1) |
| `--delay N` | input delay in vblanks (default: from the ping) |
| `--name NAME` | the name the others see |
| `--public` | host, with a lobby: list the room in Browse Rooms, with your name (Create Room adds it when Public Room is on; `online_public` in settings.ini) |
| `--bring NAME[:PIN]` | bring one of your saved player records (repeat per local player) |

- **Connecting:** through a lobby, nobody needs to forward a port (see [The lobby](#the-lobby)),
  and the host still accepts direct joins too. Without one, the host's UDP port must be
  reachable: on the same network, over a VPN such as Tailscale or ZeroTier, or with the port
  forwarded on the host's router.
- **Room codes or addresses:** a join field holding exactly five letters without I or O, in
  any case, is a room code; anything else is an address. A five-letter bare host name that looks
  like a code needs its port: `kvmbx:7650`.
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
- **Keeping time:** each machine paces itself to its own clock. A machine that has to wait for
  the others' inputs moves its clock back by that wait instead of racing to catch up (which only
  put it ahead again, to wait again a few frames later: slow, stuttering play and broken-up sound).
  Machines listen for packets while they wait for their next frame, the host passes each vblank's
  inputs on the moment everyone's are in, and waits wake as soon as a packet arrives (on Windows
  the system timer is set to 1 ms for this). The log reports waits every 10 s when there were any
  (`netplay: last 10 s: waited 44 ms for the others (3 stalls over 2 ms, worst 16 ms)`) and a total
  at the end. Measured on one machine with a simulated 15 ms ping (delay 2) and 30 ms (delay 3):
  full speed, 1 to 9 stalls in 35 s, 1 to 3 audio underruns.
- **Testing:** `NBA_NET_LAG=ms` delays every packet sent and `NBA_NET_DROP=percent` drops that
  share. `NBA_NET_NO_PUNCH=1` makes a guest ignore punch answers, so it uses the lobby's relay.
  `NBA_NET_START_AFTER=seconds` presses Start in a `--wait-start` room that long after the first
  machine joins.

### The culling aspect ratio
The widescreen patches (`runtime/src/widescreen.c`) widen the game's own visibility tests. That
changes how much work the game does per frame. Virtual time follows the instructions executed, so
two machines culling differently drift apart, even with identical inputs. The engine therefore
keeps two aspect ratios:
- the **view**, which is each player's own;
- the **culling ratio** (`H.cull_aspect`), which the game's patches use. Online it is the widest
  of all players' views. Recordings store it.

A narrower view just draws a little geometry outside the screen, which the GPU drops.

## The lobby
`tools/lobby/nbalobby.c` is a small UDP server: one C file with no dependencies (Linux, macOS,
BSD), built with the engine as `nbalobby` or by hand:
```bash
cc -O2 -o nbalobby tools/lobby/nbalobby.c
./nbalobby --port 7660 --verbose      # UDP 7660 must be reachable on the lobby's machine
```
The built-in lobby runs on a small VPS set up with `tools/lobby/server/setup.sh` (as root on a
fresh Ubuntu 24.04: `bash setup.sh prepare USER`, check `ssh USER@server`, then
`bash setup.sh lockdown`). It installs updates and automatic security updates, a firewall that
lets in only SSH and UDP 7660, fail2ban, a swap file, a sudo user with root's SSH keys, and the
lobby as a systemd service (`tools/lobby/server/nbalobby.service`) that runs as a throwaway user
with no files, devices or privileges. Lockdown then allows SSH by key only, without root.
`tools/lobby/fuzz_lobby.c` is a libFuzzer harness for the lobby's packet handling (see its
header); 5 minutes and 531,000 packet sequences found nothing.

How a game is set up through it (`src/host/netplay.c`, lobby section):
1. **Register:** the host sends REGISTER from its game socket, with the game build hash and its
   own address on its network. The lobby makes a room, answers with a room code, a secret token
   and a room id, and remembers the host's address as it sees it: its router's public address.
   The host repeats REGISTER every 5 s for the whole game, which keeps the room and its router's
   mapping alive, and sends CLOSE when it quits. A room the lobby hasn't heard from for 30 s goes.
2. **Look up:** a guest sends LOOKUP with the code from its own game socket. The lobby answers
   with the host's public and local addresses, and tells the host the guest's two addresses.
   Wrong codes, a different game build, a full or started game get an error at once, and failed
   lookups and new rooms are rate-limited per IP address (against guessing codes and filling
   the lobby). REGISTER and LOOKUP are padded to 72 bytes, more than any answer, so a forged
   source address can't use the lobby to multiply traffic.
3. **Punch:** both machines send PUNCH packets to the other's addresses, every 100 ms. Each
   outgoing packet opens a mapping in its own router for the other's address, so once both have
   sent, the packets get through, and each side answers a PUNCH with PUNCH_ACK. The first answer
   gives the guest the host's address, and the usual HELLO follows. The local address covers two
   machines behind the same router, which often can't reach each other's public address.
4. **Relay:** if no punch is answered within 3 s (one side behind a symmetric NAT, or a strict
   firewall), the guest wraps every game packet in a RELAY packet to the lobby, which forwards it
   to the host with the guest's address. A host that receives relayed packets from a machine
   answers it the same way. The lockstep protocol sees the same packets from the same addresses.
   The relay only forwards between machines in the same room, up to 300 KB/s per room. Measured
   relay traffic is about 40 bytes per packet on average (a merged frame packet is under 400),
   roughly 5 KB/s each way per guest at 57 Hz.
5. **Room list:** a public room's REGISTER also carries the host's name and how many machines
   are in the room (the host registers again as soon as that changes). Browse Rooms sends LIST
   from its own socket with the build hash; the lobby answers ROOMS with that build's public
   rooms still open to join, 20 at a time. LIST is padded to 512 bytes, more than ROOMS can be.
   An older lobby ignores LIST (the browser then says the lobby isn't answering) and an older
   game registers private rooms, so both still work with the new ones for room codes.

Privacy: player names never reach the lobby (they travel only in HELLO and SESSION, machine to
machine, or inside relayed packets it doesn't read), except the host's name for a public room,
which the lobby shows to anyone browsing with the same game build. The lobby holds a room's code, the machines'
addresses and the build hash only while the room lives, and logs room codes and counts, never
addresses.

Tested on one machine with the lobby running locally: host and guest connect by code with the
punch answered (`reached the host directly`), and with `NBA_NET_NO_PUNCH=1` on the guest,
which makes it ignore punch answers, through the relay, also with `NBA_NET_LAG=30
NBA_NET_DROP=5`. Hash logs of host and guest were identical over 3,000 vblanks in each case.
Real routers have not been tested yet: two homes behind ordinary NATs should punch, and a mobile
or carrier-grade NAT should fall back to the relay.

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
The same through a local lobby: start `./build-clang/nbalobby &`, add `--lobby 127.0.0.1` to
both, and join with the code the host prints (`netplay: room code ...`) instead of the address.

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
- **IPv6** is not supported (lobby or game).
- **Spectators and joining a game in progress:** both need savestates.
- **Savestates:** game processes run on host fibers (`runtime/src/proc.c`), so a savestate must
  include their native stacks. The plan: a fixed pool of fibers at fixed addresses, with
  snapshots taken between vblanks.
- **Rollback:** this needs savestates, and emulation several times faster than real time with
  rendering off. Today gameplay takes about 10–15 ms of a 17.4 ms frame.
