// Input recordings and state hash logs: the groundwork for netplay.
//
// A recording holds the conditions a run started from (game clock, DIP switches, aspect ratio,
// hashes of the saved data) and the cabinet inputs of every emulated vblank. Replaying it from
// the same saved data must reproduce the run exactly; a hash log (one line of machine state
// hashes per vblank) shows whether it did, and where two runs first went apart.
#ifndef NBA_REPLAY_H
#define NBA_REPLAY_H

#include <stdint.h>

#include "input.h"

typedef struct {
  uint32_t codegen;     /* RECOMP_CODEGEN_REVISION of the engine that recorded it */
  int64_t clock;        /* game clock at the start (seconds since 1970, UTC) */
  uint16_t dip;         /* DIP switch word (active low, as the I/O ASIC holds it) */
  float aspect;         /* aspect ratio of the game's visibility tests (the widescreen patches change
                           what the game does); the view itself may differ */
  uint64_t nvram_hash;  /* saved data at the start */
  uint64_t disk_hash;
} ReplayHeader;

/* Write a recording (returns 0 on success). */
int replay_record_open(const char* path, const ReplayHeader* h);
void replay_record(const InputFrame* in);

/* Read one: fills the header; replay_next gives each vblank's inputs, 0 at the end. */
int replay_play_open(const char* path, ReplayHeader* h);
int replay_next(InputFrame* in);

/* Hash log: a line per `every` vblanks with hashes of RAM, VRAM, the sound board, NVRAM and
   the disk overlay. Two logs are compared with diff (or cmp). */
int hashlog_open(const char* path, uint64_t every);
void hashlog_write(uint64_t vblank);

uint64_t replay_nvram_hash(void); /* NVRAM without the clock bytes */

void replay_close(void); /* flush and close whatever is open */

#endif
