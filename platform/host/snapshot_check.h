// The snapshot check: is snes64/render/ppu_state.h a complete description of a frame?
// Only the snapshot build (make SNAP=1) defines these; the others get empty stand-ins, as with census.h.
#pragma once
#include <stdint.h>

#ifdef SNAP
enum { kSnapBuild = 1 };
void SnapBegin(int replay, int frames);
void SnapFrameEnd(int frame, const uint32_t *pixels);
void SnapEnd(const char *path);
#else
enum { kSnapBuild = 0 };
static inline void SnapBegin(int replay, int frames) { (void)replay; (void)frames; }
static inline void SnapFrameEnd(int frame, const uint32_t *pixels) { (void)frame; (void)pixels; }
static inline void SnapEnd(const char *path) { (void)path; }
#endif
