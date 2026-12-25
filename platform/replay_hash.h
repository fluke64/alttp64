// The replay hashes, shared by the PC harness (platform/host/harness.c) and the console's
// replay test (platform/n64/replay.c), so both compute the golden values the same way.
//
//   state    work RAM (128 KB), save RAM (8 KB), VRAM, OAM, CGRAM, each as its little-endian byte image
//   frame24  the 256x224 picture as the renderer wrote it: per pixel the value 0x00RRGGBB (8 bits a channel)
//   frame15  the same picture cut to 5 bits a channel: (R>>3) | (G>>3)<<5 | (B>>3)<<10
//   audio    the 534 stereo int16 samples ZeldaRenderAudio returns for the frame
//
// Hashes are computed on values, not on host memory, so a big-endian machine gives the same numbers when it
// behaves the same. The game's headers (src/zelda_rtl.h, snes/ppu.h) must be included first.
#ifndef PLATFORM_REPLAY_HASH_H
#define PLATFORM_REPLAY_HASH_H

#include <stddef.h>
#include <stdint.h>

enum { kReplayW = 256, kReplayH = 224, kReplaySamples = 534 };

static inline uint64_t Rotl(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }
static inline uint64_t Round(uint64_t h, uint64_t v) {
  h ^= Rotl(v * 0xC2B2AE3D27D4EB4FULL, 31) * 0x9E3779B185EBCA87ULL;
  return Rotl(h, 27) * 0x9E3779B185EBCA87ULL + 0x85EBCA77C2B2AE63ULL;
}
static inline uint64_t Final(uint64_t h, uint64_t n) {
  h ^= n * 0x165667B19E3779F9ULL;
  h ^= h >> 33; h *= 0xC2B2AE3D27D4EB4FULL;
  h ^= h >> 29; h *= 0x165667B19E3779F9ULL;
  h ^= h >> 32;
  return h;
}
static inline uint64_t HashBytes(const uint8_t *p, size_t n) {
  uint64_t h = 0x27D4EB2F165667C5ULL;
  size_t i = 0;
  for (; i + 8 <= n; i += 8) {
    uint64_t v = 0;
    for (int k = 7; k >= 0; k--) v = v << 8 | p[i + k];
    h = Round(h, v);
  }
  uint64_t v = 0;
  for (size_t k = n; k-- > i;) v = v << 8 | p[k];
  return Final(Round(h, v), n);
}
// A uint16 array hashed as its little-endian byte image.
static inline uint64_t HashU16(const uint16_t *p, size_t n) {
  uint64_t h = 0x27D4EB2F165667C5ULL;
  size_t i = 0;
  for (; i + 4 <= n; i += 4)
    h = Round(h, (uint64_t)p[i] | (uint64_t)p[i + 1] << 16 | (uint64_t)p[i + 2] << 32 | (uint64_t)p[i + 3] << 48);
  uint64_t v = 0;
  for (size_t k = n; k-- > i;) v = v << 16 | p[k];
  return Final(Round(h, v), n * 2);
}
static inline uint64_t HashU32(const uint32_t *p, size_t n) {
  uint64_t h = 0x27D4EB2F165667C5ULL;
  size_t i = 0;
  for (; i + 2 <= n; i += 2)
    h = Round(h, (uint64_t)p[i] | (uint64_t)p[i + 1] << 32);
  if (i < n) h = Round(h, p[i]);
  return Final(h, n * 4);
}

typedef struct StateHashes { uint64_t wram, sram, vram, oam, cgram, all; } StateHashes;

static inline StateHashes HashState(void) {
  StateHashes s;
  Ppu *ppu = g_zenv.ppu;
  s.wram = HashBytes(g_zenv.ram, 0x20000);
  s.sram = HashBytes(g_zenv.sram, 0x2000);
  s.vram = HashU16(ppu->vram, 0x8000);
  s.oam = HashU16(ppu->oam, 0x110);
  s.cgram = HashU16(ppu->cgram, 0x100);
  uint64_t h = 0x9E3779B185EBCA87ULL;
  h = Round(h, s.wram); h = Round(h, s.sram); h = Round(h, s.vram); h = Round(h, s.oam); h = Round(h, s.cgram);
  s.all = Final(h, 5);
  return s;
}

// Clears the unused top byte of each renderer pixel (as the golden run does) and fills pix15.
static inline void ReplayCutTo15(uint32_t *pixels, uint16_t *pix15) {
  for (int i = 0; i < kReplayW * kReplayH; i++) {
    uint32_t p = pixels[i] &= 0xffffff;
    pix15[i] = (p >> 19 & 31) | (p >> 11 & 31) << 5 | (p >> 3 & 31) << 10;
  }
}

#endif
