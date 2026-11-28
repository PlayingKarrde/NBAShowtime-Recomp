// The game's CMOS image on its hard disk (see cmos_image.h and docs/disk-format.md).
#include "cmos_image.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../runtime/src/ide.h"

#define SECTOR 512
#define FMT_SECTORS 64 /* u32 cksum + the image, rounded up */
/* Data LBAs of CMOS1.FMT-CMOS3.FMT on this disk (nbashowt.chd, SHA-1 f7c56bc3...). */
static const uint64_t k_fmt_lba[3] = {0x66919, 0x66959, 0x66999};
#define PLAYER_BASE 0x0FDC
#define ENTRY (CMOS_RECORD_SIZE + 4)

uint32_t cmos_cksum(const uint8_t* d, size_t n) {
  static uint32_t t[256];
  if (!t[1])
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i << 24;
      for (int k = 0; k < 8; ++k) c = (c & 0x80000000u) ? (c << 1) ^ 0x04C11DB7u : c << 1;
      t[i] = c;
    }
  uint32_t c = 0;
  for (size_t i = 0; i < n; ++i) c = (c << 8) ^ t[((c >> 24) ^ d[i]) & 0xFF];
  for (size_t len = n; len; len >>= 8) c = (c << 8) ^ t[((c >> 24) ^ (len & 0xFF)) & 0xFF];
  return ~c;
}

static uint32_t rd32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24); }

/* The FMT file bytes (cksum + image) <-> its sectors */
static int image_from_fmt(const uint8_t* fmt, uint8_t* img) {
  if (cmos_cksum(fmt + 4, CMOS_IMAGE_SIZE) != rd32(fmt)) return -1;
  memcpy(img, fmt + 4, CMOS_IMAGE_SIZE);
  return 0;
}

static void fmt_from_image(const uint8_t* img, uint8_t* fmt) {
  memset(fmt, 0, FMT_SECTORS * SECTOR);
  wr32(fmt, cmos_cksum(img, CMOS_IMAGE_SIZE));
  memcpy(fmt + 4, img, CMOS_IMAGE_SIZE);
}

int cmos_read_disk(uint8_t* img) {
  static uint8_t fmt[FMT_SECTORS * SECTOR];
  for (int c = 0; c < 3; ++c) {
    for (int s = 0; s < FMT_SECTORS; ++s) ide_read_lba(k_fmt_lba[c] + (uint64_t)s, fmt + s * SECTOR);
    if (image_from_fmt(fmt, img) == 0) return 0;
  }
  return -1;
}

void cmos_write_disk(uint8_t* img) {
  static uint8_t fmt[FMT_SECTORS * SECTOR];
  fmt_from_image(img, fmt);
  for (int c = 0; c < 3; ++c)
    for (int s = 0; s < FMT_SECTORS; ++s) ide_write_lba(k_fmt_lba[c] + (uint64_t)s, fmt + s * SECTOR);
}

/* ---- disk overlay files: "NBADISKW", u32 1, u32 count, count x {u64 lba, 512 bytes} ---- */
typedef struct { uint64_t lba; uint8_t data[SECTOR]; } Sec;

static Sec* load_overlay(const char* path, uint32_t* count) {
  *count = 0;
  FILE* f = fopen(path, "rb");
  if (!f) return NULL;
  uint8_t h[16];
  Sec* v = NULL;
  if (fread(h, 1, 16, f) == 16 && !memcmp(h, "NBADISKW", 8) && rd32(h + 8) == 1) {
    const uint32_t n = rd32(h + 12);
    v = calloc(n ? n : 1, sizeof *v);
    for (uint32_t i = 0; v && i < n; ++i) {
      uint8_t l[8];
      if (fread(l, 1, 8, f) != 8 || fread(v[i].data, 1, SECTOR, f) != SECTOR) break;
      v[i].lba = rd32(l) | (uint64_t)rd32(l + 4) << 32;
      *count = i + 1;
    }
  }
  fclose(f);
  return v;
}

int cmos_read_saved(const char* disk_bin, uint8_t* img) {
  uint32_t n;
  Sec* v = load_overlay(disk_bin, &n);
  static uint8_t fmt[FMT_SECTORS * SECTOR];
  int ok = -1;
  for (int c = 0; c < 3 && ok != 0; ++c) {
    for (int s = 0; s < FMT_SECTORS; ++s) {
      const uint64_t lba = k_fmt_lba[c] + (uint64_t)s;
      int found = 0;
      for (uint32_t i = n; i-- > 0 && !found;) /* the last copy of a sector wins */
        if (v[i].lba == lba) { memcpy(fmt + s * SECTOR, v[i].data, SECTOR); found = 1; }
      if (!found) ide_read_lba(lba, fmt + s * SECTOR);
    }
    ok = image_from_fmt(fmt, img);
  }
  free(v);
  return ok;
}

int cmos_write_saved(const char* disk_bin, uint8_t* img) {
  uint32_t n;
  Sec* v = load_overlay(disk_bin, &n);
  static uint8_t fmt[FMT_SECTORS * SECTOR];
  fmt_from_image(img, fmt);
  Sec* out = calloc(n + 3 * FMT_SECTORS, sizeof *out);
  if (!out) { free(v); return -1; }
  uint32_t m = 0;
  for (uint32_t i = 0; i < n; ++i) {
    int fmt_sector = 0;
    for (int c = 0; c < 3; ++c) fmt_sector |= v[i].lba >= k_fmt_lba[c] && v[i].lba < k_fmt_lba[c] + FMT_SECTORS;
    if (!fmt_sector) out[m++] = v[i];
  }
  for (int c = 0; c < 3; ++c)
    for (int s = 0; s < FMT_SECTORS; ++s) {
      out[m].lba = k_fmt_lba[c] + (uint64_t)s;
      memcpy(out[m++].data, fmt + s * SECTOR, SECTOR);
    }
  free(v);
  char tmp[1200];
  snprintf(tmp, sizeof tmp, "%s.tmp", disk_bin);
  FILE* f = fopen(tmp, "wb");
  int ok = f != NULL;
  uint8_t h[16];
  memcpy(h, "NBADISKW", 8);
  wr32(h + 8, 1);
  wr32(h + 12, m);
  if (ok) ok = fwrite(h, 1, 16, f) == 16;
  for (uint32_t i = 0; ok && i < m; ++i) {
    uint8_t l[8];
    wr32(l, (uint32_t)out[i].lba);
    wr32(l + 4, (uint32_t)(out[i].lba >> 32));
    ok = fwrite(l, 1, 8, f) == 8 && fwrite(out[i].data, 1, SECTOR, f) == SECTOR;
  }
  free(out);
  if (f && fclose(f) != 0) ok = 0;
  if (!ok) { remove(tmp); return -1; }
#ifdef _WIN32
  remove(disk_bin);
#endif
  return rename(tmp, disk_bin) == 0 ? 0 : -1;
}

/* ---- records ---- */
static const uint8_t* entry(const uint8_t* img, int slot) { return img + PLAYER_BASE + slot * ENTRY; }

int cmos_record_in_use(const uint8_t* img, int slot) {
  const uint8_t* r = entry(img, slot);
  const int16_t games = (int16_t)(r[0x10] | r[0x11] << 8);
  return games > 0 || r[0x32] != 0;
}

/* names are space padded to 6, PINs to 4 */
static int field_eq(const uint8_t* f, int n, const char* s) {
  for (int i = 0; i < n; ++i) {
    char c = s && i < (int)strlen(s) ? s[i] : ' ';
    if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    if (f[i] != (uint8_t)c) return 0;
  }
  return 1;
}

int cmos_find_record(const uint8_t* img, const char* name, const char* pin) {
  for (int s = 0; s < CMOS_RECORDS; ++s) {
    const uint8_t* r = entry(img, s);
    if (cmos_record_in_use(img, s) && field_eq(r, 6, name) && (!pin || field_eq(r + 6, 4, pin))) return s;
  }
  return -1;
}

void cmos_get_record(const uint8_t* img, int slot, uint8_t* rec) { memcpy(rec, entry(img, slot), CMOS_RECORD_SIZE); }

void cmos_set_record(uint8_t* img, int slot, const uint8_t* rec) {
  uint8_t* e = img + PLAYER_BASE + slot * ENTRY;
  memcpy(e, rec, CMOS_RECORD_SIZE);
  wr32(e + CMOS_RECORD_SIZE, cmos_cksum(rec, CMOS_RECORD_SIZE));
}

int cmos_insert_record(uint8_t* img, const uint8_t* rec) {
  static const uint8_t zero[CMOS_RECORD_SIZE];
  for (int s = 0; s < CMOS_RECORDS; ++s)
    if (cmos_record_in_use(img, s) && !memcmp(entry(img, s), rec, 10)) cmos_set_record(img, s, zero);
  for (int s = 0; s < CMOS_RECORDS; ++s)
    if (!cmos_record_in_use(img, s)) { cmos_set_record(img, s, rec); return s; }
  return -1;
}

void cmos_copy_adjustments(uint8_t* img, const uint8_t* adj) {
  /* "reset player/world records" adjustments (46, 59, 60 in the operator menu; which of the two
     numberings is meant is not known, so both) keep this image's values */
  static const int keep[] = {45, 46, 58, 59, 60};
  uint8_t a[CMOS_ADJ_SIZE];
  memcpy(a, adj, sizeof a);
  for (size_t i = 0; i < sizeof keep / sizeof keep[0]; ++i) memcpy(a + 4 * keep[i], img + CMOS_ADJ_OFFSET + 4 * keep[i], 4);
  wr32(a + 400, cmos_cksum(a, 400));
  memcpy(img + CMOS_ADJ_OFFSET, a, sizeof a);
}
