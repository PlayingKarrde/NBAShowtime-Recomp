// Drives runtime/src/proc.c's own fiber switch (the one Android uses, where the C library has no
// swapcontext) through its real entry points, with the rest of the runtime stubbed. It runs on any
// x86_64 or arm64 Linux, not just Android, and is not part of the CMake build:
//
//   cc -O2 -D__ANDROID__ -D_GNU_SOURCE -Iruntime/include -Iruntime/src \
//      tests/fiber_switch/fiber_switch.c -o fiber_switch -lm && ./fiber_switch
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "recomp.h"
#include "vegas.h"

#define SLEEP_ADDR 0x80001000u
#define NPROC 40
#define ROUNDS 20000

static uint8_t ram[RECOMP_RAM_SIZE];
uint8_t* recomp_rdram = ram;
static void log_stub(const char* fmt, ...) { va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap); fputc('\n', stderr); }
void (*vegas_log)(const char* fmt, ...) = log_stub;
static const RecompProgram prog = {"test", 0, 0, 0, SLEEP_ADDR, NULL, 0};
const RecompProgram* recomp_program(void) { return &prog; }
void recomp_set_program(const RecompProgram* p) { (void)p; }
const RecompProgram* recomp_identify_program(void) { return &prog; }
static int sync_calls;
void recomp_fpu_host_sync(void) { ++sync_calls; }
void recomp_unhandled(RecompContext* ctx, uint32_t pc, const char* what) { (void)ctx; fprintf(stderr, "unhandled %s at %08X\n", what, pc); exit(3); }

static long long done[NPROC];
static int phase2;

/* A process: keeps integer and floating-point state in callee-saved registers across switches. */
__attribute__((noinline)) static void proc_body(RecompContext* ctx) {
  const uint32_t id = (uint32_t)ctx->r[29] - 0x80400000u; /* its guest stack pointer names it */
  volatile char pad[3000 + 64 * (id % 7)]; /* different stack depths */
  pad[0] = (char)id;
  uint64_t a = id * 3 + 1, b = id * 5 + 2, c = id * 7 + 3, d = id * 11 + 4, e = id * 13 + 5, f = id * 17 + 6;
  double x = id + 0.25, y = id * 2 + 0.5, z = id * 3 + 0.75, w = id * 4 + 0.125;
  for (long long n = 0;; ++n) {
    if (a != id * 3 + 1 + (uint64_t)n || b != id * 5 + 2 + 2 * (uint64_t)n || c != id * 7 + 3 + 3 * (uint64_t)n ||
        d != id * 11 + 4 || e != id * 13 + 5 + (uint64_t)n || f != id * 17 + 6 ||
        x != id + 0.25 + n || y != id * 2 + 0.5 + 2.0 * n || z != id * 3 + 0.75 || w != id * 4 + 0.125 + 0.5 * n ||
        pad[0] != (char)id) {
      fprintf(stderr, "FAIL: process %u lost state at step %lld\n", id, n);
      exit(1);
    }
    done[id] = n + 1;
    a += 1; b += 2; c += 3; e += 1; x += 1.0; y += 2.0; w += 0.5;
    /* sleep: ra = where we continue, k1 = our stack pointer (the stacks were swapped) */
    ctx->r[31] = 0x80200000u + id;
    ctx->r[27] = 0x80400000u + id;
    recomp_proc_switch_out(ctx, SLEEP_ADDR);
  }
}

static void run_rounds(RecompContext* ctx, int first) {
  for (int round = 0; round < ROUNDS; ++round)
    for (uint32_t id = 0; id < NPROC; ++id) {
      /* the first round starts each process at its entry; later ones resume it by (ra, sp) */
      ctx->r[31] = (round == 0 && first) ? 0x80100000u : 0x80200000u + id;
      ctx->r[29] = 0x80400000u + id;
      recomp_proc_switch_in(ctx);
    }
}

/* The second program's main thread, started by exec from inside a process. */
static void main2(RecompContext* ctx) {
  phase2 = 1;
  memset(done, 0, sizeof done);
  run_rounds(ctx, 1);
  for (int i = 0; i < NPROC; ++i)
    if (done[i] != ROUNDS) { fprintf(stderr, "FAIL: after exec, process %d ran %lld steps\n", i, done[i]); exit(1); }
  printf("PASS: %d processes x %d switches before and after exec (%d FPU syncs)\n", NPROC, ROUNDS, sync_calls);
  exit(0);
}

static void exec_proc(RecompContext* ctx) { recomp_proc_exec(ctx, 0x80300000u); }

RecompFunc recomp_lookup(RecompContext* ctx, uint32_t vaddr) {
  (void)ctx;
  if (vaddr == 0x80100000u) return proc_body;
  if (vaddr == 0x80300000u) return main2;
  if (vaddr == 0x80500000u) return exec_proc;
  fprintf(stderr, "FAIL: lookup %08X\n", vaddr);
  exit(1);
}

#include "proc.c"

int main(void) {
  static RecompContext ctx;
  run_rounds(&ctx, 1);
  for (int i = 0; i < NPROC; ++i)
    if (done[i] != ROUNDS) { fprintf(stderr, "FAIL: process %d ran %lld steps\n", i, done[i]); return 1; }
  /* a new process that execs another program: every fiber is thrown away, main2 starts fresh */
  ctx.r[31] = 0x80500000u;
  ctx.r[29] = 0x80600000u;
  recomp_proc_switch_in(&ctx);
  fprintf(stderr, "FAIL: exec returned (phase2 %d)\n", phase2);
  return 1;
}
