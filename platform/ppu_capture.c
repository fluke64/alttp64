// zelda3's PPU model read into the shared renderer's input: see ppu_capture.h.
#include "src/types.h"
#include "snes/ppu.h"
#include "ppu_capture.h"

void ZeldaCaptureLine(s64_line_t *out, const Ppu *ppu) {
  s64_line_clear(out);
  for (int i = 0; i < 4; i++) {
    const BgLayer *b = &ppu->bgLayer[i];
    out->bg[i].hofs = b->hScroll;
    out->bg[i].vofs = b->vScroll;
    out->bg[i].sc = (uint16_t)((b->tilemapAdr >> 8) | (b->tilemapWider ? 1 : 0) | (b->tilemapHigher ? 2 : 0));
    out->bg[i].nba = b->tileAdr;
  }
  for (int i = 0; i < 6; i++)
    out->m7[i] = ppu->m7matrix[i];
  out->m7hofs = (uint16_t)ppu->m7matrix[6];
  out->m7vofs = (uint16_t)ppu->m7matrix[7];
  out->inidisp = (uint8_t)((ppu->forcedBlank ? 0x80 : 0) | (ppu->brightness & 15));
  out->bgmode = (uint8_t)(ppu->mode | (ppu->mode == 1 ? 8 : 0));
  out->mosaic = (uint8_t)(((ppu->mosaicSize - 1) << 4) | (ppu->mosaicEnabled & 15));
  out->m7sel = (uint8_t)((ppu->m7largeField ? 0x80 : 0) | (ppu->m7charFill ? 0x40 : 0) | (ppu->m7yFlip ? 2 : 0) |
                         (ppu->m7xFlip ? 1 : 0));
  out->w12sel = (uint8_t)ppu->windowsel;
  out->w34sel = (uint8_t)(ppu->windowsel >> 8);
  out->wobjsel = (uint8_t)(ppu->windowsel >> 16);
  out->wh0 = ppu->window1left;
  out->wh1 = ppu->window1right;
  out->wh2 = ppu->window2left;
  out->wh3 = ppu->window2right;
  out->tm = ppu->screenEnabled[0];
  out->ts = ppu->screenEnabled[1];
  out->tmw = ppu->screenWindowed[0];
  out->tsw = ppu->screenWindowed[1];
  out->cgwsel = (uint8_t)((ppu->clipMode << 6) | (ppu->preventMathMode << 4) | (ppu->addSubscreen ? 2 : 0));
  out->cgadsub = (uint8_t)((ppu->subtractColor ? 0x80 : 0) | (ppu->halfColor ? 0x40 : 0) | (ppu->mathEnabled & 0x3f));
  out->coldata[0] = ppu->fixedColorR;
  out->coldata[1] = ppu->fixedColorG;
  out->coldata[2] = ppu->fixedColorB;
  // OBSEL: name base in 8K-word steps, the second table (name select + 1) 4K words after it.
  int base = ppu->objTileAdr1 >> 13, select = ((ppu->objTileAdr2 - ppu->objTileAdr1) >> 12) - 1;
  out->obsel = (uint8_t)((ppu->objSize << 5) | ((select & 3) << 3) | (base & 7));
  out->setini = (uint8_t)(ppu->m7extBg_always_zero ? 0x40 : 0);
}

void ZeldaCaptureLineM7(s64_line_t *out, const Ppu *ppu) {
  for (int i = 0; i < 6; i++)
    out->m7[i] = ppu->m7matrix[i];
}

void ZeldaCaptureLineWindows(s64_line_t *out, const Ppu *ppu) {
  out->wh0 = ppu->window1left;
  out->wh1 = ppu->window1right;
  out->wh2 = ppu->window2left;
  out->wh3 = ppu->window2right;
}

void ZeldaCaptureMemory(s64_frame_t *frame, const Ppu *ppu) {
  frame->vram = ppu->vram;
  frame->cgram = ppu->cgram;
  frame->oam = ppu->oam;
}
