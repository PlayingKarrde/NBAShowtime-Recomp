#!/usr/bin/env python3
"""List (and export) the player records NBA Showtime keeps in its CMOS image.

The game keeps one 0x7FF0-byte CMOS image (the BIOS shadow of NVRAM offsets 0..0x7FEF) and saves it to
three files on its hard disk, CMOS1.FMT / CMOS2.FMT / CMOS3.FMT, as `u32 cksum(image), image`. At boot it
loads the first copy whose checksum is right. Player records are gcr table 0 of that image (350 entries of
76 bytes + u32 cksum, from offset 0xFDC); the six world records are table 1 (12 bytes + cksum, 0x7D3C).
See docs/disk-format.md ("Player records").

Sources, in order of preference: the engine's disk overlay (`disk.bin`, NBADISKW) on top of the raw disk
image (`chdman extracthd` of nbashowt.chd); the overlay alone (fine once the game has saved its CMOS, i.e.
after one game or one visit to the operator menu); a bare CMOS image (`--cmos`, e.g. nvram.bin, whose
chip copy can be stale, see the docs).

usage:
  tools/records/nbarecords.py [--image work/nbashowt.img] [--disk ~/.local/share/NBAShowtimeRecomp/disk.bin]
                              [--cmos FILE] [--copy 1|2|3] [--show-pin] [--all]
                              [list | world | export SLOT OUT.bin | json]
PINs are masked unless --show-pin is given.
"""
import argparse, json, struct, sys

SECTOR = 512
CMOS_SIZE = 0x7FF0
# Data LBAs of the three copies on this disk (nbashowt.chd, SHA-1 f7c56bc3...). From the partition-0
# directory: LBA = 0x10 (partition start) + 0x339 + 8 * start cluster (52410 / 52418 / 52426).
FMT_LBA = {1: 0x66919, 2: 0x66959, 3: 0x66999}
FMT_SECTORS = (CMOS_SIZE + 4 + SECTOR - 1) // SECTOR  # 64

PLAYER_BASE, PLAYER_SIZE, PLAYER_COUNT = 0xFDC, 76, 350
WORLD_BASE, WORLD_SIZE, WORLD_COUNT = 0x7D3C, 12, 6
WORLD_NAMES = ["rebounds", "3-pointers", "dunks", "assists", "steals", "points"]

_T = []
for i in range(256):
    c = i << 24
    for _ in range(8):
        c = ((c << 1) ^ 0x04C11DB7) & 0xFFFFFFFF if c & 0x80000000 else (c << 1) & 0xFFFFFFFF
    _T.append(c)


def cksum(data):
    """POSIX cksum (BIOS syscall 72, 0x80017210): CRC-32/MSB over the bytes, then the length, inverted."""
    c = 0
    for x in data:
        c = ((c << 8) & 0xFFFFFFFF) ^ _T[((c >> 24) ^ x) & 0xFF]
    n = len(data)
    while n:
        c = ((c << 8) & 0xFFFFFFFF) ^ _T[((c >> 24) ^ (n & 0xFF)) & 0xFF]
        n >>= 8
    return c ^ 0xFFFFFFFF


def load_overlay(path):
    with open(path, "rb") as f:
        d = f.read()
    if d[:8] != b"NBADISKW":
        sys.exit(f"{path}: not a disk overlay (NBADISKW)")
    ver, count = struct.unpack_from("<II", d, 8)
    if ver != 1:
        sys.exit(f"{path}: overlay version {ver}, expected 1")
    out, o = {}, 16
    for _ in range(count):
        (lba,) = struct.unpack_from("<Q", d, o)
        out[lba] = d[o + 8 : o + 8 + SECTOR]
        o += 8 + SECTOR
    return out


def read_fmt(n, image, overlay):
    """The bytes of CMOSn.FMT (crc word + image), or None if a sector is unavailable."""
    parts = []
    for s in range(FMT_SECTORS):
        lba = FMT_LBA[n] + s
        if overlay is not None and lba in overlay:
            parts.append(overlay[lba])
        elif image is not None:
            image.seek(lba * SECTOR)
            parts.append(image.read(SECTOR))
        else:
            return None
    return b"".join(parts)[: CMOS_SIZE + 4]


def pick_cmos(args):
    if args.cmos:
        with open(args.cmos, "rb") as f:
            data = f.read()
        return data[:CMOS_SIZE], f"{args.cmos} (raw CMOS image)"
    image = open(args.image, "rb") if args.image else None
    overlay = load_overlay(args.disk) if args.disk else None
    if image is None and overlay is None:
        sys.exit("give --disk and/or --image (or --cmos)")
    copies = [args.copy] if args.copy else [1, 2, 3]
    for n in copies:  # the game's order: the first copy with a good checksum wins
        fmt = read_fmt(n, image, overlay)
        if fmt is None:
            print(f"CMOS{n}.FMT: not in the overlay (add --image)", file=sys.stderr)
            continue
        (crc,) = struct.unpack_from("<I", fmt, 0)
        if cksum(fmt[4:]) != crc:
            print(f"CMOS{n}.FMT: bad checksum, skipped", file=sys.stderr)
            continue
        return fmt[4:], f"CMOS{n}.FMT"
    sys.exit("no CMOS copy with a good checksum")


def entries(cmos, base, size, count):
    for i in range(count):
        o = base + i * (size + 4)
        data = cmos[o : o + size]
        (crc,) = struct.unpack_from("<I", cmos, o + size)
        yield i, data, crc == cksum(data)


def text(b):
    return b.decode("latin-1")


def decode_player(slot, d, ok, show_pin):
    h = lambda off: struct.unpack_from("<h", d, off)[0]
    teams = struct.unpack_from("<I", d, 0x0A)[0]
    rec = {
        "slot": slot,
        "crc_ok": ok,
        "name": text(d[0:6]),
        "pin": text(d[6:10]) if show_pin else "****",
        "teams_defeated_mask": teams,
        "teams_defeated": bin(teams & 0x1FFFFFFF).count("1"),
        "allstar_complete": bool(teams & 0x20000000),
        "age": struct.unpack_from("<H", d, 0x0E)[0],
        "games": h(0x10),
        "wins": h(0x12),
        "two_pt": [h(0x16), h(0x14)],
        "three_pt": [h(0x1A), h(0x18)],
        "dunks": [h(0x1E), h(0x1C)],
        "rebounds": h(0x20),
        "assists": h(0x22),
        "steals": h(0x24),
        "stat_26": h(0x26),
        "stat_28": h(0x28),
        "points_for": h(0x2A),
        "points_against": h(0x2C),
        "trivia": h(0x2E),
        "streak": struct.unpack_from("<b", d, 0x30)[0],
        "allstar_progress": d[0x31],
        "created_player": d[0x32] != 0,
        "created_attrs": list(d[0x33:0x3D]),
        "created_bonus_points": d[0x44],
        "created_raw": d[0x32:0x4C].hex(),
    }
    return rec


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--image", help="raw disk image (chdman extracthd of nbashowt.chd)")
    ap.add_argument("--disk", help="the engine's disk overlay (disk.bin)")
    ap.add_argument("--cmos", help="a bare CMOS image instead (e.g. nvram.bin)")
    ap.add_argument("--copy", type=int, choices=[1, 2, 3], help="read only CMOSn.FMT")
    ap.add_argument("--show-pin", action="store_true", help="print PINs (masked by default)")
    ap.add_argument("--all", action="store_true", help="list empty slots too")
    ap.add_argument("cmd", nargs="?", default="list", choices=["list", "world", "export", "json"])
    ap.add_argument("rest", nargs="*")
    args = ap.parse_args()

    cmos, src = pick_cmos(args)
    players = list(entries(cmos, PLAYER_BASE, PLAYER_SIZE, PLAYER_COUNT))

    if args.cmd == "export":
        if len(args.rest) != 2:
            sys.exit("usage: export SLOT OUT.bin  (writes the 76 record bytes, PIN included)")
        slot = int(args.rest[0], 0)
        _, data, ok = players[slot]
        if not ok:
            print(f"warning: slot {slot} has a bad checksum", file=sys.stderr)
        with open(args.rest[1], "wb") as f:
            f.write(data)
        print(f"slot {slot} ({text(data[:6]).rstrip()}) -> {args.rest[1]}")
        return

    if args.cmd == "world":
        print(f"world records from {src}")
        for i, d, ok in entries(cmos, WORLD_BASE, WORLD_SIZE, WORLD_COUNT):
            pin = text(d[6:10]) if args.show_pin else "****"
            val = struct.unpack_from("<h", d, 10)[0]
            print(f"  {i} {WORLD_NAMES[i]:<10} {text(d[:6])} {pin} {val:5d}{'' if ok else '  BAD CRC'}")
        return

    recs = [decode_player(i, d, ok, args.show_pin) for i, d, ok in players if args.all or any(d) or not ok]
    if args.cmd == "json":
        json.dump({"source": src, "records": recs}, sys.stdout, indent=1)
        print()
        return
    bad = sum(1 for _, _, ok in players if not ok)
    used = sum(1 for _, d, _ in players if any(d))
    print(f"player records from {src}: {used} of {PLAYER_COUNT} slots used, {bad} bad checksums")
    print("slot name   pin  age games wins  str teams  pf/g  pa/g trivia created")
    for r in recs:
        g = r["games"] or 1
        teams = "ALL" if r["teams_defeated"] == 29 else str(r["teams_defeated"])
        if r["allstar_complete"]:
            teams += "*"
        flag = "" if r["crc_ok"] else "  BAD CRC"
        created = " ".join(f"{a:2d}" for a in r["created_attrs"]) if r["created_player"] else "-"
        print(f"{r['slot']:4d} {r['name']} {r['pin']} {r['age']:3d} {r['games']:5d} {r['wins']:4d} {r['streak']:4d}"
              f" {teams:>5} {r['points_for'] / g:5.1f} {r['points_against'] / g:5.1f} {r['trivia']:6d} {created}{flag}")


if __name__ == "__main__":
    main()
