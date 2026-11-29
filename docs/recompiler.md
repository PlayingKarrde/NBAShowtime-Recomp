# Recompiler — status and findings

## Running the game
`nbashowtime` (built when SDL3 development files are installed) opens a window, renders the
Banshee output with OpenGL at any resolution and plays the DCS2 sound board's audio, paced to
real time. Pacing, audio and input run at every emulated vblank (`vegas_vblank_hook`), not just
at buffer swaps, so loading screens are paced too, and at most about 80 ms of audio is queued.
The recompiled game is a separate library (`nbagame.so`, built next to the executable when
`generated/` exists) that the engine loads at startup; see [launcher.md](launcher.md). Run it
from the repository root after dumping the entry state (a launcher build instead finds
everything in `data/` next to the executable, and reads the disk from `nbashowt.chd`):

    ./build/nbashowtime [--game nbagame.so] [--aspect auto|16:9] [--scale S] [--window WxH] [--fullscreen] [--no-sound]
                        [--volume PERCENT] [--vsync] [--perf]

Timing comes from the arcade's 57 Hz vblank alone. `--vsync` also makes each swap wait for the
display's next refresh, which removes tearing. That works best on 120 Hz+ displays; on a 60 Hz
display a frame can wait almost a whole refresh. Vsync is never the clock: drivers differ in what
they do with swap intervals. On Wayland/NVIDIA an interval of 2 is ignored, and SDL reported
119.88 Hz for a display whose swaps blocked every 6.94 ms. Two clocks also fight and hold frames
for an extra refresh. `--volume` defaults to 300%, because the board's output is quiet (gameplay
RMS around -40 dBFS before the gain). The sound card's clock never quite matches the emulated one, so the host keeps about
`audio_buffer_ms` (settings.ini, default 60) of sound queued by playing up to 0.5% faster or
slower, and refills with silence only if a stall longer than that runs the queue dry. An
underrun summary is printed at exit even without `--perf`. `--perf` prints once per 60 frames:
- host time versus game time;
- presentation gaps and late frames;
- sound-board traffic and audio level;
- the audio queue: its level against the `audio_buffer_ms` target, the playback speed used to hold
  it there (within 0.5%), and any underruns, silence refills or dropped samples;
- where game time went (instructions, Count reads, IDE, Banshee, I/O ASIC).

Keys: Esc (or L3 + R3) opens the menu, F11 or Alt+Enter toggles fullscreen, F2 cycles the aspect ratio (Auto, 4:3, 16:10, 16:9, 21:9, 32:9; the
window title shows the current one).

| | Player 1 | Player 2 | Players 3/4 |
|---|---|---|---|
| Stick | arrows | I J K L | gamepad |
| A / B / Turbo | Z / X / C (or Left Shift) | Q / W / E | gamepad |
| Start / Coin | 1 / 5 | 2 / 6 | 3, 4 / 7, 8 |

Gamepads are players 1-4 in connection order:
- The left stick is analog, using all 7 positions of the 49-way stick; the D-pad works too.
- South = A, East = B, West or any shoulder/trigger = Turbo, Start = Start, Back = Coin.

F9 adds a service credit, F10 is the test switch (the operator menu, see
[Other programs](#other-programs-exec)), and - / = change the volume.
`NBA_PRESS=port:mask:from:to[,...]` scripts presses for tests (see `src/host/input.c`).
If the game stops swapping buffers for 10 s of game time, it prints a stall report: disk and sound
counters, recent guest functions and a host stack trace. `NBA_STALL_EXIT=1` quits after the report. With `--dump DIR --dump-start N --dump-every N --frames N --hidden --unthrottled` it
writes frames for comparison with the software renderer. Frame 3600 at 2x matches it with a mean
difference of 0.5/255, and about 0.4% of pixels differ visibly, all at triangle edges. Unthrottled,
it runs about twice as fast as real time at 1280x960. In gameplay it needs about 580 ms of host
time per second of game on average, and 860 ms in the worst second.

## Widescreen
By default (`--aspect auto`) the render aspect ratio follows the window's, clamped to 4:3..32:9,
and changes live when the window is resized or goes fullscreen; the render scale follows the window
too unless `--scale` is given. `--aspect 16:9` (or 21:9, any ratio) fixes it, with black bars when
the window differs. Either way it is "Hor+" widescreen. The game keeps its focal length, and
the renderer shows game X from 256 - 192*aspect to 256 + 192*aspect, so the 3D view widens. The 2D
HUD stays centred at its original proportions, and full-screen 2D menus are pillarboxed.

The game normally drops anything outside its 512x384 screen, at two levels:
- **Object bounding boxes** (801A0D18, 801A1008/801A1114) are tested against the screen. Their
  centre and right-edge constants are data and are shifted at boot, and again whenever the aspect ratio changes
  (`runtime/src/widescreen.c`).
- **The per-triangle clipper** (801A2C48) rejects, trivially accepts and clips against x = 0 and
  x = 512. Its 512s are data and patched at boot. Its 0s are instructions, which the recompiler
  replaces through `Program::insn_override` (in `tools/recomp/src/main.cpp`) with code that reads
  `recomp_ws_xmin`.
- **Players** are culled as a whole first (80135A40, which sets bit 1 of the player's flags at
  +0x1B0; the draw routine 80138C3C skips players without it). In view space a player is hidden
  when |x| > z·k, and k ends in a factor of 1.05 at 0x801F2458 that fits the 4:3 view. Hor+ widens
  the visible half-width at every depth by aspect ÷ 4/3, so that factor is scaled by the same
  amount. Without it, players just outside the 4:3 area vanished (25 times in 75 s of play;
  none after).

At 4:3 every patch is neutral: the same run produces identical triangle counts.

2D sprites (HUD, text) are laid out for the 4:3 screen. The game parks unused player panels, such as
a third "INSERT COINS", just outside it and relies on the clip window to hide them. In widescreen the
renderer therefore keeps sprites inside the original 4:3 area. A triangle counts as a sprite when all
three of its 1/w values are equal and at least 0.02. Sprites are drawn at fixed layer depths
(measured 1/18 to 1/1.6), while world geometry stays at or below 0.0112. The exception is a sprite
that covers the whole 512x384 screen. This is an overlay, such as the white flash on camera cuts
(one textured quad with 1/w = 1). Its left and right edges are moved out to the widened view so it
covers the whole frame. The raw Y of every
triangle is bottom-up (lower-left origin), so screen row 0 is Y = 383.

## Build
Players build the game with the launcher instead; see [launcher.md](launcher.md). By hand:
```bash
git submodule update --init                                               # third_party/libchdr
cmake -S . -B build -G Ninja && cmake --build build                       # builds nbarecomp
./build/tools/recomp/nbarecomp generate-vegas work/dumps/entry_ram.bin    # BIOS + game -> generated/*.c
cmake -S . -B build -G Ninja && cmake --build build                       # picks up generated/, builds smoke
./build/smoke work/dumps/entry_ram.bin work/dumps/entry_regs.json 400     # run the recompiled game on stubs
```
Other commands: `nbarecomp analyze …` (writes out/analysis/{report.txt,functions.csv,game.s}),
`nbarecomp disasm <bin> <addr> [count]`.
`tools/mame/run_dump.sh` regenerates `work/dumps/entry_ram.bin` + `entry_regs.json` (RAM and CPU registers
at the moment the game's crt0 starts).

## Code generation (tools/recomp/src/cfg.*, codegen.*)
- **Functions**: 1,982 in total. 1,540 come from the call and pointer analysis, plus 442 found in
  unreachable gaps after a function's last reachable instruction (static functions reached only through
  pointers we didn't spot). 103 of them are syscall stubs.
- **Control flow**: each body is walked by following branches from its entry, so strings embedded in the
  code are never emitted. 32 gcc switch tables are recovered and emitted as C `switch` statements;
  18 `jr reg` remain unresolved and go through `recomp_lookup` at runtime.
- **Emitted C**: one C function per guest function (`func_XXXXXXXX(RecompContext*)`), with gotos for
  internal labels.
  - The branch condition is evaluated before the delay slot runs; branch-likely runs its slot only when taken.
  - `jal` is a direct C call. `jalr`, unknown targets and unresolved jumps go through
    `recomp_lookup` (a binary search of `func_table.c`).
  - Jumps and branches that leave the function become tail calls.
- **Registers**: GPRs are 64-bit, with 32-bit results sign-extended. The FPU runs in FR=0 mode (doubles are
  even/odd pairs), confirmed from the SR register. FCSR condition codes are emulated.
- **Memory**: `recomp_phys(addr) = addr & 0x1FFFFFFF`. Physical addresses below 8 MB hit host RAM directly;
  anything else calls `recomp_mmio_read/write` (hardware registers).
- **Floats**: compiled with `-ffp-contract=off`, and `madd.s` is emitted unfused. Float-to-int conversions
  give defined results for NaN and overflow.
- **FP exceptions** (`runtime/src/fpu.c`): the game's crt0 sets FCSR = `0x01000C00` (FS = flush denormals,
  Invalid and Divide-by-zero traps enabled). On the board, 0/0, sqrt(-x), inf-inf, a signalling compare
  (`c.lt`, `c.le`, …) with a NaN operand, or an out-of-range float->int conversion never yields a NaN: it
  traps (ExcCode 15) into the BIOS FP handler (`0x800135CC`), which decodes the faulting COP1
  instruction and writes a replacement result into the exception frame. Generated code computes each
  result into a temporary and, only when it is not finite, calls `recomp_fpe_arith` /
  `recomp_fpe_invalid`, which raise the exception through the recompiled BIOS handler the same way
  interrupts are delivered and take the destination value back from the frame. `ctc1 $31` goes through
  `recomp_set_fcsr`, which mirrors FS and the rounding mode into the host MXCSR (FTZ/DAZ, RC).
- **Instruction overrides**: `Program::insn_override` maps a guest address to replacement C
  (game patches that need runtime values); the emitted line is marked `/* patched */`.
- **Not yet translated** (8 sites, all `recomp_unhandled`): 64-bit mul/div, ldl/ldr/sdl/sdr, and
  immediate traps. They probably all sit in strings or dead code.
- All 18 generated files compile cleanly with gcc `-Wall -Wextra`. `-Wmisleading-indentation` caught a
  real codegen bug: tail calls after `if (c)` weren't braced. That's fixed.

## BIOS recompilation (generate-vegas)
`generate-vegas` treats the full 8 MB RAM snapshot as one image (base 0x80000000) with two code sections:
- **BIOS** 0x80004000–0x8001BAC0, rooted at the 100 non-empty syscall table entries: 567 functions,
  18 jump tables, 2 unresolved `jr`.
- **Game** 0x80100000–0x801E5E50: 1,982 functions, as before.
- **Data-resident routines**: `jal` targets that land inside RAM but outside both code sections are
  recompiled as small blocks (target up to `jr ra`). These are the CP0 Count helpers at 0x800295E0/F8
  (BIOS) and 0x803597A8/B0 (game).
In total that's 2,553 functions. Syscalls go through `recomp_bios_syscall()`, which reads the handler
from the table in guest RAM (0x8002B3C8) and calls the recompiled function. The BIOS's assembly
exception/interrupt entry (k0/k1, eret) is not used; the runtime will deliver interrupts natively.

## Other programs (exec)
The BIOS can replace the game with another program: exec (syscall 45, see
[syscalls.md](syscalls.md#exec-syscall-45)) loads a file from the disk at 0x80100000 and jumps to
it. The test switch uses it to start the operator menu, **DIAG.EXE**, which is recompiled too:

```bash
./build/tools/recomp/nbarecomp generate-vegas work/dumps/entry_ram.bin --diag work/game/diag_80100000.bin
```
(`--diag` defaults to that path; without the file the game is built alone.) It writes a second unit
next to the first: `diag_funcs_NNN.c`, `diag_funcs.h` and `diag_func_table.c`, with functions named
`diag_XXXXXXXX` (`Program::prefix`), since its addresses overlap the game's. DIAG.EXE:
0x80100000–0x801647A0 text, data to 0x8017FBD4; 1,150 functions, 35 jump tables, 1 unresolved `jr`.
`generated/programs.c` lists the programs (`RecompProgram`: name, text range, CRC-32 of the
text, process sleep routine, function table) and the game library exports it.

At run time:
- The BIOS exec's `jalr` into the loaded program (`0x80017060`, `Program::exec_jalr`) is emitted
  as `recomp_exec(ctx, entry)`. That identifies the program in RAM by its text CRC, makes it the
  current program, and starts its entry on a fresh host fiber (`recomp_proc_exec`): the old
  program's processes are dropped (its memory was just overwritten), and exec never nests host
  stacks however often the menu is entered.
- `recomp_lookup` resolves addresses at or above 0x80100000 in the current program's table; the
  BIOS stays in the main table. The BIOS calls the program's interrupt and callback pointers
  through it, so they reach the right code.
- Each program has its own copy of the process scheduler (DIAG.EXE: resume `jr ra` at
  0x80132278, back-jumps to 0x8013227C, sleep 0x80131AB0). The generator emits the switches per
  program and `proc.c` checks the current program's sleep routine.
- The engine (`src/host/main.c`) only applies the widescreen patches while the game is loaded,
  re-applies them to a freshly loaded game, and shows other programs at 4:3.
- **Leaving the menu**: EXIT does `exec("BOOT.COM")`, the disk's boot loader, which would load
  GAME.EXE through more programs. Those aren't recompiled, so for a program it doesn't know
  `recomp_exec` calls the engine's `reboot_to_game`: a warm reboot into the boot snapshot (RAM
  and CPU registers from `entry_ram.bin` / `entry_regs.json`), with the BIOS's CMOS copy filled
  from the NVRAM, where the menu wrote its adjustments. The game then boots normally ("CMOS: OK").
  The disk overlay and the hardware models keep running; the game resets the sound board and
  video as it starts.

Getting the image: run the engine with `NBA_EXEC_DUMP=DIR` and press the test switch (F10, or
`NBA_PRESS=0:10:600:640`). Every exec saves the loaded image as `DIR/exec_<address>_<file CRC>.bin`;
DIAG.EXE's is `exec_80100000_8FEC5288.bin`. Copy it to `work/game/diag_80100000.bin`. (A recomp that
doesn't know DIAG.EXE yet stops right after the dump with "program not recompiled".) The launcher
rebuilds the same image from the disk with `assets/boot/diag_recipe.bin`:

    python3 tools/recipe/make_recipe.py --ram work/game/diag_80100000.bin --out assets/boot/diag_recipe.bin

Testing the menu headless: `NBA_PRESS` port 3 is the player 1 stick (mask 1 up, 2 down, 4 left,
8 right), port 1 mask 10 button A. From boot: `0:10:600:640` opens the menu (it is ready about
frame 1000), and each stick or button press needs about 60 frames.

## Smoke test (tests/smoke/smoke.c)
```bash
./build/smoke work/dumps/entry_ram.bin work/dumps/entry_regs.json work/nbashowt.img 300 --quiet
```
Runs the recompiled BIOS and game from the game's entry point on the runtime machine model
(`runtime/src/vegas_machine.c`: CP0 and interrupts; `ide.c`: disk; `nile.c`: VRC5074 interrupt
controller and UART). See [hardware.md](hardware.md).

**Current state** (`SMOKE_SECONDS=300 ./build/smoke … 2000 --quiet`, about 780 s of virtual time):
- Glide initialises the Banshee; its command FIFO is parsed and rendered by the software reference
  renderer (attract mode, player intros and in-game play render correctly, also at 2x), and by the
  OpenGL renderer in the `nbashowtime` executable.
- vblank, the BIOS tick, NVRAM, disk reads/writes and the process scheduler (about 960 processes created,
  560k switches) all work; the game keeps streaming from disk (about 1 M sectors), apparently looping
  its attract sequence.
- The **emulated DCS2 sound board** boots, receives the sound program and the sound banks, and produces
  continuous audio (not played on the host yet).
- The BIOS FP exception handler is exercised (about 260 traps, e.g. a divide by zero at `0x80124898`).
  Before FP exceptions were modelled, a NaN reached the arcsine table search `func_80198F80`, which
  never terminates for a NaN argument, and the BIOS watchdog fired about 90 s in.

## Game processes (runtime/src/proc.c)
(The operator menu has the same scheduler at other addresses; see [Other programs](#other-programs-exec).)

The game's scheduler (main loop `0x801B4270`) resumes a process by restoring its registers, swapping
`sp` with `k1` and doing `jr ra` into it (`0x801B4760`). Processes give control back from sleep
(`0x801B3F98`, 407 call sites) or exit (`0x801B4088`) by swapping stacks and jumping into the middle of
the scheduler (`0x801B4764`). C can't express that, so:
- every game process runs on its own **host fiber** (ucontext on Linux, Fibers on Windows);
- the generator emits `recomp_proc_switch_in` at the scheduler's `jr ra` (then continues at
  0x801B4764) and `recomp_proc_switch_out` at the jumps back;
- a fiber is resumed when its saved resume address and stack match what the scheduler restored;
  otherwise a new fiber starts at that address. All guest register save/restore stays guest code.

## Timing (loop edges)
Every backward branch charges its body size to an instruction budget (`RECOMP_LOOP`, 2,223 edges).
When the budget runs out the runtime advances virtual time and delivers interrupts. This lets loops
that only poll RAM (e.g. waiting for the vblank counter) see interrupts, and keeps timing
deterministic (useful for netplay later).

## Debugging aids
- `cmake -DRECOMP_TRACE_CALLS=ON` records every function entry in a ring buffer. The smoke test dumps
  it at `exit()` or at `BREAK_AT=<hex address>`.
- Smoke env vars: `TRACE_FILES` (open/read/close), `TRACE_IDE` (disk commands), `TRACE_IOASIC`,
  `IDE_DISCARD_WRITES`. On timeout it prints a host backtrace with `func_XXXXXXXX` frames, and any
  console text still queued.

Earlier run, with stub syscalls:
Loads the MAME RAM and register snapshot and calls `func_80100000` (crt0) with stub hooks
(syscalls return 0, hardware reads return 0, Count advances 125,000 per read).
Result: the recompiled code runs crt0 and the game's init through **about 300 BIOS syscalls**, then spins
waiting for something (probably an interrupt-driven counter), and the 10 s watchdog stops it.
Evidence that the generated code is correct:
- syscall 72 is called with `(0x80100000, 0xE5E50)`, exactly the code section's start and size (probably
  a cache flush).
- the game's own printf prints readable messages through syscall 20, including the formatted line
  "The STACK POINTER is OK (807fffa8)".
- the failures that follow are the expected ones for stubbed services: malloc fails (syscall 4 probably
  returns the heap or memory size and we return 0), and the Glide error callback fires (no Banshee).
- **The game made no direct hardware (MMIO) accesses at all**. Hardware goes through BIOS syscalls, so the
  syscall layer is the main job of the runtime.

Syscalls seen so far: 4, 20 (write: fd, buf, len), 21 (many calls with ioctl-like codes 0x69xx),
47, 54 (called for 0..31, probably installing interrupt or exception handlers), 72 (cache flush?), 94.

## Decoder
`tools/recomp/src/mips_decoder.*` decodes the full MIPS IV / R5000 set (integer, 64-bit, COP0, COP1, COP1X).
I cross-checked it against MAME's `unidasm -arch mips3le` over the entire code section (235,408 words).
Every word matches except string bytes embedded in code and one padding word that is never executed
(`0x80140e5c`, which we decode as `tlbwi` and MAME shows as raw cop0).

## Game image layout
| range | contents |
|---|---|
| 0x80100000–0x801E5E50 | code (about 920 KB, 235k instructions) |
| 0x801E5E50–0x8035A470 | data / rodata (starts with the copyright banners and the Glide 3.10 version string) |
| 0x8035A470–0x807FC000 | BSS (zeroed by crt0) |

## Analysis results
- **1,540 functions**: 1,162 found from `jal` targets, 249 from lui/addiu function pointers in code,
  149 from function pointers in data, 2 from tail jumps.
- **Indirect control flow**: 80 `jalr` (function-pointer calls) and 50 `jr` through non-`ra` registers
  (jump tables). The recompiler needs a runtime lookup table from guest address to host function, plus
  jump-table recovery.
- **Strings inside the code section**: 11 places. Code discovery must be recursive (follow control flow),
  not a linear sweep.
- **Floating point**: mostly single precision (S 11,431 vs D 219, W 851). It uses `madd.s`/`msub.s`
  (R5000 fused multiply-add instructions), `trunc.w.s` and `cvt`. crt0 sets FCSR = 0x01000C00:
  flush-to-zero on, and traps on invalid operations and divide-by-zero. Flush and rounding behaviour matter for
  deterministic results, which online play will need later.
- **Calls outside the code**: `0x803597B0` (×20) is `mfc0 v0,$9`, which reads the CP0 Count register, and
  `0x803597A8` (×2) resets Count with `mtc0 zero,$9`. The game measures time with the Count register, which
  runs at half the CPU clock (125 MHz on a 250 MHz R5000). The runtime has to provide it.
- **`break` ×173**: gcc's divide-by-zero / overflow checks after `div`.

## Next steps
1. **Map the BIOS syscall table.** Disassemble the BIOS syscall dispatcher (the BIOS lives in low RAM in
   `entry_ram.bin`, and the exception vector is at 0x80000180) to learn what each of the 103 syscalls does
   (memory, files on the hard disk, PCI, interrupts, timers). Then implement them natively in the runtime.
   This is the biggest single piece.
2. **Interrupts / vblank.** Whatever the game spins on is presumably updated by an interrupt handler
   registered through syscall 54. The runtime has to call those handlers at the right times
   (vblank at 57 Hz, timers).
3. **Process dispatcher.** The game has a cooperative multitasking system ("Starting process dispatcher").
   Its stack-switching code can't map onto plain C calls and will need host fibers or coroutines.
4. **Glide 3 high-level replacement.** Find the Glide entry points in the image (strings such as
   `grTexChromaRangeExt` and the 3.10.00.0126 build tag) and replace them with a modern renderer.
   That is where higher resolution and widescreen come in.
5. Audit the 442 gap-discovered functions and the remaining unreached code for missed entry points.
   Resolve the 18 unresolved `jr`.
