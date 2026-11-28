// Input recordings and state hash logs (see replay.h).
//
// Recording file, all little-endian:
//   "NBAINPUT", u32 version (1), u32 codegen revision, i64 clock, u16 DIP, u16 0, f32 aspect,
//   u64 NVRAM hash, u64 disk hash, then 10 bytes per vblank: u16 SYSTEM, u16 IN1, u16 IN2 (all
//   active high), u8 stick[4] (x | y << 4).
#include "replay.h"

#include <stdio.h>
#include <string.h>

#include "../../runtime/src/banshee.h"
#include "../../runtime/src/dcs2.h"
#include "../../runtime/src/ide.h"
#include "../../runtime/src/nvram.h"
#include "../../runtime/src/statehash.h"
#include "recomp.h"
#include "vegas.h"

#define REPLAY_VERSION 1u
#define HEADER_SIZE 48
#define FRAME_SIZE 10

static FILE *g_rec, *g_play, *g_hash;
static uint64_t g_hash_every = 1;

static void put16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t* p, uint32_t v) { put16(p, (uint16_t)v), put16(p + 2, (uint16_t)(v >> 16)); }
static void put64(uint8_t* p, uint64_t v) { put32(p, (uint32_t)v), put32(p + 4, (uint32_t)(v >> 32)); }
static uint16_t get16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t get32(const uint8_t* p) { return get16(p) | (uint32_t)get16(p + 2) << 16; }
static uint64_t get64(const uint8_t* p) { return get32(p) | (uint64_t)get32(p + 4) << 32; }

int replay_record_open(const char* path, const ReplayHeader* h) {
  g_rec = fopen(path, "wb");
  if (!g_rec) { fprintf(stderr, "cannot write the recording %s\n", path); return -1; }
  uint8_t b[HEADER_SIZE] = {0};
  memcpy(b, "NBAINPUT", 8);
  put32(b + 8, REPLAY_VERSION);
  put32(b + 12, h->codegen);
  put64(b + 16, (uint64_t)h->clock);
  put16(b + 24, h->dip);
  uint32_t a;
  memcpy(&a, &h->aspect, 4);
  put32(b + 28, a);
  put64(b + 32, h->nvram_hash);
  put64(b + 40, h->disk_hash);
  if (fwrite(b, 1, sizeof b, g_rec) != sizeof b) { fprintf(stderr, "cannot write the recording %s\n", path); return -1; }
  return 0;
}

void replay_record(const InputFrame* in) {
  if (!g_rec) return;
  uint8_t b[FRAME_SIZE];
  put16(b, in->sys), put16(b + 2, in->in1), put16(b + 4, in->in2);
  memcpy(b + 6, in->stick, 4);
  fwrite(b, 1, sizeof b, g_rec);
}

int replay_play_open(const char* path, ReplayHeader* h) {
  g_play = fopen(path, "rb");
  if (!g_play) { fprintf(stderr, "cannot read the recording %s\n", path); return -1; }
  uint8_t b[HEADER_SIZE];
  if (fread(b, 1, sizeof b, g_play) != sizeof b || memcmp(b, "NBAINPUT", 8) != 0) {
    fprintf(stderr, "%s is not a recording\n", path);
    return -1;
  }
  if (get32(b + 8) != REPLAY_VERSION) { fprintf(stderr, "%s: recording version %u is not supported\n", path, get32(b + 8)); return -1; }
  h->codegen = get32(b + 12);
  h->clock = (int64_t)get64(b + 16);
  h->dip = get16(b + 24);
  const uint32_t a = get32(b + 28);
  memcpy(&h->aspect, &a, 4);
  h->nvram_hash = get64(b + 32);
  h->disk_hash = get64(b + 40);
  return 0;
}

int replay_next(InputFrame* in) {
  uint8_t b[FRAME_SIZE];
  if (!g_play || fread(b, 1, sizeof b, g_play) != sizeof b) return 0;
  in->sys = get16(b), in->in1 = get16(b + 2), in->in2 = get16(b + 4);
  memcpy(in->stick, b + 6, 4);
  return 1;
}

uint64_t replay_nvram_hash(void) { return state_hash(nvram_mem(), NVRAM_SIZE - 8, 0); }

int hashlog_open(const char* path, uint64_t every) {
  g_hash = fopen(path, "w");
  if (!g_hash) { fprintf(stderr, "cannot write the hash log %s\n", path); return -1; }
  g_hash_every = every ? every : 1;
  fprintf(g_hash, "# vblank cycles ram vram dcs nvram disk\n");
  return 0;
}

void hashlog_write(uint64_t vblank) {
  if (!g_hash || vblank % g_hash_every) return;
  fprintf(g_hash, "%llu %llu %016llx %016llx %016llx %016llx %016llx\n", (unsigned long long)vblank,
          (unsigned long long)g_vegas.cop0.cycles, (unsigned long long)state_hash(recomp_rdram, RECOMP_RAM_SIZE, 0),
          (unsigned long long)state_hash(g_banshee_vram, BANSHEE_VRAM_SIZE, 0), (unsigned long long)dcs2_state_hash(),
          (unsigned long long)replay_nvram_hash(), (unsigned long long)ide_overlay_hash());
}

void replay_close(void) {
  if (g_rec) fclose(g_rec);
  if (g_play) fclose(g_play);
  if (g_hash) fclose(g_hash);
  g_rec = g_play = g_hash = NULL;
}
