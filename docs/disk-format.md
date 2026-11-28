# NBA Showtime disk image — findings so far

Source: `work/nbashowt.img`, extracted with `chdman extracthd` from `rom/…zip:nbashowt/nbashowt.chd`.
The CHD checks out against MAME's record for `nbashowt` (SHA1 f7c56bc3dcbebc434de58034986179ae01127f87),
which MAME lists as "NBA Showtime NBA on NBC (ver 2.0, Apr 25 1999)". The logical size is 3,228,696,576 bytes (6,306,048 sectors).

Boot ROM `showtime_mar15_1999.u27`: little-endian MIPS, banner "BIOS FOR SHOWTIME USING BANSHEE".
MAME shows a 640x480 display at 57 Hz.

## Partition table (sector 0), all fields u32 LE
| off | value | meaning |
|---|---|---|
| 0x00 | 'TRAP' (0x50415254) | magic |
| 0x04 | 5 | ? (version or slot count) |
| 0x0C | 0x603900 | total sectors |
| 0x14.. | {start, size, type} × 4 | partitions, in 512-byte sectors |

| # | start sector | sectors | size | type | notes |
|---|---|---|---|---|---|
| 0 | 0x10 | 0x186A00 | 800 MB | 1 (file) | main FS, has GAME.EXE (616,733 per dir) |
| 1 | 0x186A10 | 0x30D400 | 1.6 GB | 0 (raw) | starts with raw 16-bit pixel-like data — probably streamed assets |
| 2 | 0x493E10 | 0x155CC0 | 700 MB | 1 (file) | second FS, has GAME.EXE (424,455 per dir) |
| 3 | 0x5E9AD0 | 0x186A0 | 50 MB | 0 (raw) | all zero (scratch/audits?) |

## File-system partitions (type 1)
- Superblock at partition offset 0x400: `80 12 01 34` magic (0x34011280), then 8, 0x43, 0x351/0x2EF, 0x10, 4, 0x40, 0x18000.
  - 0x43 = sector of a FAT-like table (partition offset 0x8600) with u16 next-links, 0 = end of chain.
  - 8 is probably sectors per cluster (4 KB).
- Directory entries are 24 bytes: name[12] (each 4-byte word byte-reversed, e.g. "EMAG" "EXE." = GAME.EXE),
  u32 size **in 32-bit words**, u32 timestamp, u32 start cluster (4 KB).
- For contiguous files, **data LBA = partition start + 0x339 + 8 × start cluster**. Checked on GAME.EXE
  (616,733 words = 2,466,932 bytes, cluster 51805), DIAG.EXE (cluster 51677, LBA 0x65231 = partition offset
  0x0CA44200 below), AUDITS.FMT and CMOS1-3.FMT. The partition-0 directory holding them is at LBA 0x625E1.
  FAT chains step by +4 per link, and how they map onto clusters is not solved yet (fragmented files).

## Executables found (partition 0, partition-relative offsets)
Both start with `u32 CRC-32 of the rest`, `u32 load address = 0x80100000`, then raw MIPS code (crt0 clears BSS up to
0x807FC000). This is the format the BIOS exec loads; see [syscalls.md](syscalls.md#exec-syscall-45).
- **0x0CA44200**: **DIAG.EXE**, the operator menu (523,228 bytes, one contiguous extent; CRC `0x8FEC5288`).
  Contains "Phoenix Vegas", "Mother GOOSE - R5000", "Diagnostics - Version", "Apr 21 1999", and Glide 3
  (`@#%3.10.00.0126`, "fxPCI for DOS"). The launcher rebuilds it from `assets/boot/diag_recipe.bin`.
- **0x004CD200**: second executable (about 1.15 MB). Contains "Voodoo2 InitCode $Revision: 52 $" and Glide env strings —
  possibly an older build or a utility.
- Raw `start*4096` / contiguous reads do **not** reproduce clean file boundaries, so files are fragmented per the FAT.

## Game image dumped from MAME (current source of truth)
`tools/mame/run_dump.sh` boots MAME from a **clean state** every time (its own nvram/diff/cfg dirs under
`work/mame-state`). This matters because the game writes to its hard disk on first boot (MAME keeps that in a
`.dif` file), and later boots then take a different path. `tools/mame/dump_game.lua` saves RAM the first time the
game's crt0 runs.

Boot chain observed: BIOS (ROM, copies itself to low RAM) → 16 KB loader at 0x80100000 → intermediate program at
0x80100000 (crt0 `lui t0,0x8014`) → **game** at 0x80100000 (crt0 `lui t0,0x8036`).

Output: `work/game/game_80100000.bin` + `.json`
- load/entry 0x80100000, image end 0x8035A470 (2,466,928 bytes), BSS 0x8035A470–0x807FC000 (all zero at entry)
- code runs to about 0x801E6000 (about 920 KB of text); the rest is data. Only 41 of 602 image pages change during play.
- sha1 25b81a0d8f01d810cd2090d1f66fda564723df8f
- The executable copy found on disk at partition offset 0x0CA44200 is **not** this build (it is a different program).

## Player records (CMOS1.FMT / CMOS2.FMT / CMOS3.FMT)
Player records (initials + PIN, career stats, the created player) and the six world records are not a file
of their own. They are tables inside the game's **CMOS image**: the 0x7FF0-byte BIOS shadow of NVRAM offsets
0x0000–0x7FEF (at `0x8002C508`; syscall 103 returns that pointer and size). The game saves the whole image
to three files on partition 0 and loads it back from them at boot, so **the disk copy, not `nvram.bin`, is
what a boot starts from**. `tools/records/nbarecords.py` lists the records in a `disk.bin` overlay and/or
the raw disk image (`list`, `world`, `json`, `export SLOT OUT.bin`; PINs masked unless `--show-pin`).

All checksums below are POSIX `cksum` (BIOS syscall 72, `0x80017210`): CRC-32 with polynomial 0x04C11DB7,
MSB first, initial value 0, then the length bytes (least significant first, until zero), then inverted.
All values are little endian.

### Files
| file | data LBA | contents |
|---|---|---|
| `AUDITS.FMT` | 0x668F1 (40 sectors) | text: the CMOS layout and the operator-menu audit/adjustment definitions (`cmos size 32768 audits 201 adjustments 100 gcrtables 2`, `cmosgcr entrysize 76 numentries 350`, `cmosgcr entrysize 12 numentries 6`, then `item`/`startaudit`/`startadjust` lines). Rewritten at every boot (`0x80155800`); not needed to read records. |
| `CMOS1.FMT` | 0x66919 (64 sectors) | `u32 cksum(image)`, then the 0x7FF0-byte image. 0x7FF4 bytes (8189 words). |
| `CMOS2.FMT` | 0x66959 | identical copy |
| `CMOS3.FMT` | 0x66999 | identical copy |

The game rewrites the files in place (same clusters, same directory entries and FAT sectors). The factory
disk already holds a full image with records in it. On first boot the engine's `disk.bin` picks up exactly
these sectors: LBAs 0x11F–0x122 (FAT), 0x625E1–0x625E8 (directory) and 0x668F1–0x669D8 (the four files).

### CMOS image layout
Set up by syscall 58 from the game's 0x94-byte layout block (`0x80155800`: size 0x8000, 201 audits,
100 adjustments, two gcr tables {76, 350} and {12, 6}). Image offsets equal NVRAM offsets.
| offset | size | contents |
|---|---|---|
| 0x0000 | 0x800 | unused (zero) |
| 0x0800 | 201 × 8 | audits: {u32 value, u32 cksum(value)} each (syscalls 64–66) |
| 0x0E48 | 100 × 4 + 4 | adjustments: u32 value × 100, then one u32 cksum of the 400 bytes (syscalls 67–69) |
| **0x0FDC** | 350 × 80 | **gcr table 0: player records**, each {76 bytes, u32 cksum(those 76 bytes)} |
| **0x7D3C** | 6 × 16 | **gcr table 1: world records**, each {12 bytes, u32 cksum} |
| 0x7D9C | to 0x7FF0 | unused (zero) |
| (0x7FF8) | 8 | RTC registers, NVRAM only, not part of the image |

Gcr entries are read and written through syscalls 70 (`get(table, index, buf)`) and 71
(`set(table, index, buf)`). The read copies the entry, then checks its cksum: 0 = OK, −12 = bad checksum
(the bytes are copied anyway), −1 = layout not set up, −10 = bad table, −11 = bad index. The write stores
the bytes and the new cksum in the shadow and marks them dirty, so the BIOS also writes them to the NVRAM chip.

### Player record (76 bytes)
Each human has a working copy: 4 slots of 0x68 bytes at `0x803FE418` (s32 record index or −1, then the 76
bytes); scratch record buffer `0x803FABC8`. Field names come from the update code (`0x80155B08`), the
high-score page sort callbacks (`0x80156724`–`0x80156DB0`) and the world-record check (`0x8015629C`).
| off | type | field |
|---|---|---|
| 0x00 | char[6] | name (initials), space padded; letters, space, `!` |
| 0x06 | char[4] | PIN, ASCII digits (space where not entered) |
| 0x0A | u32 (unaligned) | teams defeated: bit t set when the human beat team t (0–28, the 29 NBA teams). Bit 29: Midway all-star challenge completed (ALL-STAR CHAMPIONS) |
| 0x0E | u16 | LRU age: set to 0 whenever the record plays; the slot with the largest age is replaced first (the 29 factory records start with 1) |
| 0x10 | s16 | games played (high-score pages need ≥ 4) |
| 0x12 | s16 | games won |
| 0x14 / 0x16 | s16 | 2-point shots attempted / made (likely; points = 2 × 0x16 + 3 × 0x1A + 2 × 0x1E) |
| 0x18 / 0x1A | s16 | 3-point shots attempted (likely) / made (BEST SHOOTER) |
| 0x1C / 0x1E | s16 | dunks attempted (likely) / made (BEST DUNKER) |
| 0x20 | s16 | rebounds |
| 0x22 | s16 | assists |
| 0x24 | s16 | steals |
| 0x26, 0x28 | s16 | two more career totals summed from the per-game stats (not identified: blocks / turnovers?) |
| 0x2A | s16 | total points scored (BEST OFFENSE = 0x2A / games) |
| 0x2C | s16 | total points allowed (BEST DEFENSE) |
| 0x2E | s16 | trivia points (TRIVIA MASTERS), copied from the game, not summed |
| 0x30 | s8 | streak: +n = n wins in a row, −n = n losses (BEST WINSTREAK) |
| 0x31 | u8 | all-star challenge progress (all-star team wins; reset when all 29 teams are first beaten) |
| 0x32 | u8 | created player present (non-zero) |
| 0x33 | u8[10] | created-player attribute points, probably in the audit order: height, weight, power, speed, 2-pt, 3-pt, steal, block, dunk, dribble (a fresh player has 7 in each) |
| 0x3D | u8[7] | created-player appearance (head, uniform, nickname, …), not decoded |
| 0x44 | u8 | unspent attribute points: +2 every third win while the total stays under 120 |
| 0x45 | u8[3] | created player, not decoded |
| 0x48 | u32 | created-player colour: 0xA5 tag in the low byte, then three packed components (read at `0x8017AD4C`), or 0 |

Bytes 0x32–0x4B are zero for a record without a created player. A record whose games and created-player
flag are both zero counts as a free slot.

### World record (12 bytes)
`name[6]`, `pin[4]`, `s16 value`. Index 0–5: most rebounds, 3-pointers, dunks, assists, steals and points
in one game (from the page's name table at `0x801FEF78`).

### Lookup, insertion and limits
- **350 records at most**. Records are found by a 10-byte compare of name + PIN (`0x80156180`), in slot
  order, so the first match wins. Name + PIN combinations also unlock hidden characters (e.g. table near
  `0x80190B4C`); those are not records.
- New record (`0x8015658C`): the first slot (not in use by another player this game) with games ≤ 0 and no
  created player; otherwise the slot with the largest age at +0x0E (later slots win ties). Audits 137
  ("NUMBER OF PLAYER RECORDS") and 138 ("NUMBER OF LRU RECORDS") count the two cases. The new record is
  zeroed and gets the 10 name/PIN bytes. There is no index or count to update: a record is just its slot.
- After each game (`0x801560E0`) the game rewrites the age of every record whose read fails the checksum
  check, which also gives it a fresh checksum; as written, records that read fine are left alone.

### When the game loads and writes them
1. **Boot** (`0x80114EF0`): `0x801ABCC8` reads `CMOS1.FMT`, then `CMOS2.FMT`, then `CMOS3.FMT` straight into
   the shadow (each tried up to 4 times) and keeps the first whose cksum matches. If none does, the shadow is
   zeroed. Because this bypasses the BIOS dirty map, the NVRAM chip (and so `nvram.bin`) only gets the bytes
   the game later sets through syscalls; it is not a reliable copy of the records.
2. Then `0x80155800` rewrites `AUDITS.FMT` and sets up the layout, and `0x80155948` checks all 350 records:
   **if any one has a bad checksum, the whole table is reset** to the 29 factory records (from the game
   image at `0x80343824`; age 1; 16 with 5 games played, 13 with only a created player) plus 321
   empty slots, and the world records to their defaults
   (`0x803440C0`). Adjustment 46 (reset both), 59 (CLEAR PLAYER RECORDS, default 1) and 60 (CLEAR WORLD
   RECORDS, default 1) do the same resets once and clear themselves.
3. During a game, records are read and written in place through syscalls 70 and 71. The attract-mode
   high-score pages copy all 350 into a `malloc`ed 26,600-byte array (`*0x80343820`) and `qsort` it.
4. **End of game** (`0x80155B08`): each human's record gets games +1, the win/loss, streak, teams-defeated
   bit, points for/against and the per-game stats added; world records are checked; then `0x801ABEAC`
   writes the shadow to all three `.FMT` files. The same save runs when the operator menu is entered and at
   a few other points (`0x801007F0`, `0x801168E8`, `0x8011E274`, `0x8017B4D8`, `0x8018E5D4`).

### Moving a record to another install
- Copy the 76 bytes, recompute the entry cksum, and write both into a slot of the target image. Then
  recompute the file's leading cksum over the 0x7FF0 bytes and write all three `.FMT` copies (the game takes
  the first valid copy, so a stale but valid `CMOS1.FMT` would win over an updated `CMOS2.FMT`). One bad
  entry cksum wipes every record at the next boot.
- Avoid two records with the same name + PIN: only the lower slot is ever found.
- The image also carries audits and adjustments. Two machines that should boot identically need identical
  `.FMT` contents (and identical `nvram.bin`, since the BIOS reads the chip before the game loads the disk).
- Replacing a PIN changes the lookup key: the player then has to enter the replacement PIN. In lockstep the
  PIN is typed as ordinary joystick input that both peers see, so a dummy PIN only hides the real one if
  that is what gets typed.

## Next steps
1. Disassemble the boot ROM's disk/FS loader. It loads GAME.EXE, so it defines the exact format.
2. Cross-check by booting in MAME (`mame nbashowt`) and dumping RAM 0x80100000+ after load
   (gives the in-memory image directly, a good reference for the recompiler).
