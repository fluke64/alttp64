// PPU and sound census hooks. Only the census build defines them; the hash
// build gets empty stand-ins so harness.c reads the same either way.
#pragma once

#ifdef CENSUS
enum { kCensusBuild = 1 };
void CensusBegin(int replay, int frames);
void CensusFrameBegin(int frame);
void CensusFrameEnd(int frame);
void CensusEnd(const char *path);
#else
enum { kCensusBuild = 0 };
static inline void CensusBegin(int replay, int frames) { (void)replay; (void)frames; }
static inline void CensusFrameBegin(int frame) { (void)frame; }
static inline void CensusFrameEnd(int frame) { (void)frame; }
static inline void CensusEnd(const char *path) { (void)path; }
#endif
