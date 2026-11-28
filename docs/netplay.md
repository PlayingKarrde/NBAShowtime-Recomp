# Netplay — groundwork and plan

Online play needs the game to be **deterministic**: two machines that start from the same
state and feed it the same inputs must stay in the same state. This page covers the tools that
check this, what has been measured, and the plan built on it.

## Recording, replaying and hashing
```
nbashowtime --record FILE     # record every vblank's inputs
nbashowtime --replay FILE     # play them back instead of the controls; quits at the end
nbashowtime --hash-log FILE [--hash-every N]   # one line of state hashes per vblank
nbashowtime --clock T         # fixed game clock from T (seconds since 1970, UTC)
```
- **Inputs:** a recording holds one `InputFrame` per emulated vblank (`src/host/input.h`): the
  SYSTEM, IN1 and IN2 ports and the four 49-way sticks, 10 bytes. This is what the game reads
  from the cabinet, and it is also what netplay peers will exchange.
- **Starting conditions:** the header (`src/host/replay.c`) stores the game clock, the DIP
  switches, the aspect ratio, the game code revision and hashes of the NVRAM and disk overlay.
  A replay applies the clock, DIP switches and aspect ratio. It warns when the saved data or code
  revision differ, since playback would then go differently. Record and replay with `--no-save`,
  or from the same copy of a save folder.
- **Fixed clock:** the game reads a real-time clock (`runtime/src/nvram.c`). Normally that is the
  host's local time. When recording, replaying or with `--clock`, it starts at a fixed value and
  advances with game time, shown as UTC.
- **Fixed aspect ratio:** recording or replaying keeps the aspect ratio fixed for the whole run
  (see below why). Window size and render scale don't affect the game and can change freely.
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

## What was measured
- **Two live runs and a replay agree** (Linux, clang build). The same scripted inputs were
  recorded twice and replayed once, over 9,170 vblanks: boot, attract mode, team select and
  about two minutes of a real match. Every hash matched on every vblank. The replay also ran at
  a different window size and render scale.
- **The hashes catch a changed input.** Pressing P1 A for one vblank (1200) changes the RAM hash
  at the next line (1201).
- **The aspect ratio changes the game.** With the same inputs at 16:9 instead of 4:3, the
  virtual cycle count first differs at vblank 2492, and by swap 8500 the score is 0–10 instead
  of 5–13. RAM differs from vblank 0, because the widescreen patches change game data.
  - Why: the culling patches (`runtime/src/widescreen.c`) change how much work the game does per
    frame. Virtual time follows the instructions executed, so interrupts land at different points
    and the game drifts apart.
  - Result: until that is changed, every player in a session must use the same aspect ratio.

Not yet checked: Linux against Windows builds, and gcc against clang builds of the game library.
Builds made by the launcher's Zig should match on the same architecture.

## Plan
1. **Lockstep netplay with input delay** (next). Each peer sends its local `InputFrame` bits for
   vblank N + D (D frames of input delay, chosen from the ping). Every peer runs vblank N only
   once it has everyone's input for it. Sessions start from a fresh boot with the host's NVRAM,
   disk overlay, DIP switches and aspect ratio, and a fixed clock. Peers compare hash log lines
   every few seconds to catch a desync. The engine and game library builds must match, so peers
   exchange `RECOMP_CODEGEN_REVISION` and a hash of the game library first.
   - Engine changes: the menu must not pause the game, saved data goes to a scratch copy, and
     the stall and pacing code waits for the network.
2. **Bring your own player record.** Once the on-disk record format is decoded, each player sends
   their own records. Every peer builds the same session disk from them, with PINs replaced by a
   dummy so they don't show on everyone's screen. Afterwards each peer writes back only its own
   player's updated record.
3. **Savestates.** Game processes run on host fibers (`runtime/src/proc.c`), so a savestate must
   include their native stacks. The plan: a fixed pool of fibers at fixed addresses and a
   snapshot taken between vblanks.
4. **Rollback.** This needs savestates, and emulation several times faster than real time with
   rendering off. Today gameplay takes about 10–15 ms of a 17.4 ms frame.
