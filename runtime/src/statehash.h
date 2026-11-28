// A fast 64-bit hash of machine state, for checking that two runs (or two netplay peers) are in
// the same state. Not cryptographic: it only has to make accidental collisions unlikely.
#ifndef NBA_STATEHASH_H
#define NBA_STATEHASH_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static inline uint64_t state_hash_mix(uint64_t h) {
  h ^= h >> 33;
  h *= 0xFF51AFD7ED558CCDull;
  h ^= h >> 33;
  h *= 0xC4CEB9FE1A85EC53ull;
  h ^= h >> 33;
  return h;
}

/* Four independent lanes over 8-byte words (fast on large buffers), folded at the end. */
static inline uint64_t state_hash(const void* data, size_t n, uint64_t seed) {
  const uint8_t* p = (const uint8_t*)data;
  const uint64_t k = 0x9E3779B97F4A7C15ull;
  uint64_t a = seed ^ k, b = seed + k, c = ~seed, d = seed * k + 1;
  size_t i = 0;
  for (; i + 32 <= n; i += 32) {
    uint64_t w[4];
    memcpy(w, p + i, 32);
    a = (a ^ w[0]) * k;
    b = (b ^ w[1]) * k;
    c = (c ^ w[2]) * k;
    d = (d ^ w[3]) * k;
  }
  uint64_t t = 0;
  for (size_t j = 0; i < n; ++i, ++j) t |= (uint64_t)p[i] << (8 * (j & 7));
  return state_hash_mix(a ^ state_hash_mix(b ^ state_hash_mix(c ^ state_hash_mix(d ^ t ^ n))));
}

#endif
