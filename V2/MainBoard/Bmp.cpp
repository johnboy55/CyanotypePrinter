#include "Bmp.h"

static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t u32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint8_t luma(uint8_t r, uint8_t g, uint8_t b) { return (uint8_t)((299u * r + 587u * g + 114u * b + 500) / 1000); }

bool bmpOpen(BmpReadFn rd, void *ctx, uint32_t fileSize, BmpInfo &i, std::string *why) {
  auto fail = [&](const char *m) { if (why) *why = m; return false; };
  uint8_t h[54];
  if (fileSize < sizeof h || !rd(ctx, 0, h, sizeof h)) return fail("file too short");
  if (h[0] != 'B' || h[1] != 'M') return fail("not a BMP file");
  i.dataAt = u32(h + 10);
  uint32_t dib = u32(h + 14);
  int32_t w = (int32_t)u32(h + 18), ht = (int32_t)u32(h + 22);
  i.bits = u16(h + 28);
  if (dib < 40) return fail("old BMP format not supported");
  if (u32(h + 30) != 0) return fail("compressed BMP not supported");
  if (i.bits != 8 && i.bits != 24) return fail("only 8-bit and 24-bit BMP");
  if (w < 1 || w > 4000 || ht == 0 || ht > 4000 || ht < -4000) return fail("image size out of range");
  i.w = w;
  i.bottomUp = ht > 0;
  i.h = ht > 0 ? ht : -ht;
  i.stride = (((uint32_t)i.bits * i.w + 31) / 32) * 4;
  if (i.bits == 8) {
    i.paletteAt = 14 + dib;
    i.paletteN = u32(h + 46);
    if (i.paletteN == 0 || i.paletteN > 256) i.paletteN = 256;
    if (i.paletteAt + 4 * i.paletteN > i.dataAt) i.paletteN = 0;      // no palette in the file: index = gray
  }
  if ((uint64_t)i.dataAt + (uint64_t)i.stride * i.h > fileSize) return fail("file is cut short");
  return true;
}

bool bmpDecode(BmpReadFn rd, void *ctx, const BmpInfo &i, uint8_t *dst, uint8_t *row, std::string *why) {
  uint8_t gray[256];
  for (int k = 0; k < 256; k++) gray[k] = (uint8_t)k;
  if (i.paletteN) {
    uint8_t pal[1024];
    if (!rd(ctx, i.paletteAt, pal, 4 * i.paletteN)) { if (why) *why = "cannot read the palette"; return false; }
    for (uint32_t k = 0; k < i.paletteN; k++) gray[k] = luma(pal[4 * k + 2], pal[4 * k + 1], pal[4 * k]);
  }
  for (int r = 0; r < i.h; r++) {
    uint32_t src = i.bottomUp ? i.h - 1 - r : r;
    if (!rd(ctx, i.dataAt + src * i.stride, row, i.stride)) { if (why) *why = "read error"; return false; }
    uint8_t *d = dst + (size_t)r * i.w;
    if (i.bits == 8) for (int c = 0; c < i.w; c++) d[c] = gray[row[c]];
    else for (int c = 0; c < i.w; c++) d[c] = luma(row[3 * c + 2], row[3 * c + 1], row[3 * c]);
  }
  return true;
}
