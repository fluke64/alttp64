#ifndef ZELDA3_TYPES_H_
#define ZELDA3_TYPES_H_

#include <stdint.h>
#include <stdlib.h>
#include <stdbool.h>

// Build time config options
enum {
  kEnableLargeScreen = 1,
  // How much extra spacing to add on the sides
  kPpuExtraLeftRight = kEnableLargeScreen ? 96 : 0,
};

typedef uint8_t uint8;
typedef int8_t int8;
typedef uint16_t uint16;
typedef int16_t int16;
typedef uint32_t uint32;
typedef int32_t int32;
typedef uint64_t uint64;
typedef int64_t int64;
typedef unsigned int uint;

#define arraysize(x) sizeof(x)/sizeof(x[0])
#define sign8(x) ((x) & 0x80)
#define sign16(x) ((x) & 0x8000)

#ifdef _MSC_VER
#define countof _countof
#define NORETURN __declspec(noreturn)
#define FORCEINLINE __forceinline
#define NOINLINE __declspec(noinline)
#else
#define countof(a) (sizeof(a)/sizeof(*(a)))
#define NORETURN
#define FORCEINLINE inline
#define NOINLINE
#endif

#ifdef _DEBUG
#define kDebugFlag 1
#else
#define kDebugFlag 0
#endif

static FORCEINLINE uint16 abs16(uint16 t) { return sign16(t) ? -t : t; }
static FORCEINLINE uint8 abs8(uint8 t) { return sign8(t) ? -t : t; }
static FORCEINLINE int IntMin(int a, int b) { return a < b ? a : b; }
static FORCEINLINE int IntMax(int a, int b) { return a > b ? a : b; }
static FORCEINLINE uint UintMin(uint a, uint b) { return a < b ? a : b; }
static FORCEINLINE uint UintMax(uint a, uint b) { return a > b ? a : b; }

// windows.h defines this too
#ifdef HIBYTE
#undef HIBYTE
#endif

// ---- alttp64 byte order ----------------------------------------------------------------------------------------
// The game's memory images (work RAM, save RAM, asset tables) keep the SNES's little-endian layout on every host.
// Multi-byte values in them go through little-endian views: packed structs with GCC's scalar_storage_order. A view
// is an lvalue at any alignment, and on a little-endian host it compiles to a plain access. Its elements have no
// address: GCC refuses &, and with -Werror=scalar-storage-order an array view does not decay to a pointer, so a
// host-order pointer to little-endian data cannot be made by accident.
// A struct or union nested in a view type keeps the host order unless it carries LE_VIEW itself; GCC does not warn.
#include <stddef.h>  // offsetof, for pointers into views of structs
#define HOST_BIG_ENDIAN (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
#define LE_VIEW __attribute__((packed, scalar_storage_order("little-endian")))
typedef struct LE_VIEW { uint16 v; } le16_t;
typedef struct LE_VIEW { int16 v; } les16_t;
typedef struct LE_VIEW { uint32 v; } le32_t;
typedef struct LE_VIEW { uint16 a[0x10000]; } le16a_t;
typedef struct LE_VIEW { int16 a[0x10000]; } les16a_t;
typedef struct LE_VIEW { uint32 a[0x8000]; } le32a_t;
#define LE16(p) (((le16_t *)(p))->v)
#define LES16(p) (((les16_t *)(p))->v)
#define LE32(p) (((le32_t *)(p))->v)
#define LE16A(p) (((le16a_t *)(p))->a)
#define LES16A(p) (((les16a_t *)(p))->a)
#define LE32A(p) (((le32a_t *)(p))->a)
// A pointer that walks little-endian words: le16_t *p = LE16_PTR(name) + i; then p[k].v, (p++)->v.
// name is an array from variables.h or assets.h (they define ADDR_<name>).
#define LE16_PTR(name) ((le16_t *)ADDR_##name)
#define LES16_PTR(name) ((les16_t *)ADDR_##name)
// memcpy of little-endian bytes (from RAM or an asset) into an array of host-order words, such as the PPU's video
// RAM, CGRAM or OAM: on every host the words end up as memcpy leaves them on a little-endian one. An odd last byte
// replaces the low half of its word.
static inline void MemcpyLEToHost16(uint16 *dst, const void *src, size_t nbytes) {
  const uint8 *s = (const uint8 *)src;
  size_t i = 0;
  for (; i < nbytes / 2; i++)
    dst[i] = LE16(s + 2 * i);
  if (nbytes & 1)
    dst[i] = (dst[i] & 0xff00) | s[nbytes - 1];
}
// Copies n host-order words into little-endian words (e.g. a table in the source into RAM).
// (GCC flags an le16_t * passed as void *, so the destination is typed.)
static inline void CopyHostToLE16(le16_t *dst, const uint16 *src, size_t n) {
  for (size_t i = 0; i < n; i++)
    dst[i].v = src[i];
}

// BYTE, HIBYTE, WORD and DWORD take a name from variables.h and work through its address, ADDR_<name>, so they
// also work on word variables. On anything else they do not compile; use the _OF forms instead:
//   BYTE_OF(x), HIBYTE_OF(x)   bits 0-7 and 8-15 of an lvalue held in host order; for a one-byte x, HIBYTE_OF is
//                              the byte after it, as on the SNES
//   WORD_OF(b), DWORD_OF(b)    the little-endian word or long that starts at the one-byte lvalue b
#define BYTE(x) ((ADDR_##x)[0])
#define HIBYTE(x) ((ADDR_##x)[1])
#define WORD(x) LE16(ADDR_##x)
#define DWORD(x) LE32(ADDR_##x)
#define load24(x) (LE32(ADDR_##x) & 0xffffff)
#define LE_LO_INDEX(x) (HOST_BIG_ENDIAN ? sizeof(x) - 1 : 0)
#define LE_HI_INDEX(x) (sizeof(x) == 1 ? 1 : HOST_BIG_ENDIAN ? sizeof(x) - 2 : 1)
#define BYTE_OF(x) (((uint8 *)&(x))[LE_LO_INDEX(x)])
#define HIBYTE_OF(x) (((uint8 *)&(x))[LE_HI_INDEX(x)])
#define ONE_BYTE_ADDR(b) ((uint8 *)&(b) + 0 * sizeof(char[sizeof(b) == 1 ? 1 : -1]))
#define WORD_OF(b) LE16(ONE_BYTE_ADDR(b))
#define DWORD_OF(b) LE32(ONE_BYTE_ADDR(b))
// ---- end of alttp64 byte order ------------------------------------------------------------------------------
#define XY(x, y) ((y)*64+(x))

#ifndef swap16
static inline uint16 swap16(uint16 v) { return (v << 8) | (v >> 8); }
#endif

typedef struct Point16U {
  uint16 x, y;
} Point16U;

typedef struct PointU8 {
  uint8 x, y;
} PointU8;

typedef struct Pair16U {
  uint16 a, b;
} Pair16U;

typedef struct PairU8 {
  uint8 a, b;
} PairU8;

typedef struct ProjectSpeedRet {
  uint8 x, y;
  uint8 xdiff, ydiff;
} ProjectSpeedRet;

typedef struct OamEnt {
  uint8 x, y, charnum, flags;
} OamEnt;

typedef struct MemBlk {
  const uint8 *ptr;
  size_t size;
} MemBlk;
MemBlk FindIndexInMemblk(MemBlk data, size_t i);

void NORETURN Die(const char *error);

#endif  // ZELDA3_TYPES_H_
