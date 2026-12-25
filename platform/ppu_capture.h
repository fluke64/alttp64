// This game's glue to the shared renderer's input (snes64/render/ppu_state.h): zelda3's PPU model (snes/ppu.h)
// read into an s64_line_t. Built on the PC and on the N64. The game's headers (src/types.h, snes/ppu.h) must be
// included first.
#ifndef PLATFORM_PPU_CAPTURE_H
#define PLATFORM_PPU_CAPTURE_H

#include "../snes64/render/ppu_state.h"

// The register state of zelda3's PPU model now. Fields the model does not keep get the values it implies:
//   BGMODE bit 3 (BG3 priority) is set in mode 1, as the game always writes 9 (ppu_write asserts 7 or 9);
//   no 16x16 background tiles, no window logic, no SETINI bits, no OAM priority rotation (ppu_write asserts each);
//   OBSEL from the sprite sizes and name bases the model keeps.
void ZeldaCaptureLine(s64_line_t *out, const Ppu *ppu);
// Only the mode 7 matrix's first six (M7A-M7Y, written by registers 0x1b-0x20), into a line otherwise current.
void ZeldaCaptureLineM7(s64_line_t *out, const Ppu *ppu);
// Only the window positions (WH0-WH3, registers 0x26-0x29).
void ZeldaCaptureLineWindows(s64_line_t *out, const Ppu *ppu);

// The frame's memory, as pointers into the model.
void ZeldaCaptureMemory(s64_frame_t *frame, const Ppu *ppu);

#endif
