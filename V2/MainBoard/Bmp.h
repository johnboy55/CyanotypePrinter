// Bmp.h - reads uncompressed 8-bit and 24-bit BMP files into 8-bit gray. Plain C++, no Arduino.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string>

struct BmpInfo {
  int w = 0, h = 0, bits = 0;
  bool bottomUp = true;
  uint32_t dataAt = 0, stride = 0;
  uint32_t paletteAt = 0, paletteN = 0;
};

// Reads n bytes at file position `at` into dst; false on a short read.
using BmpReadFn = bool (*)(void *ctx, uint32_t at, void *dst, size_t n);

bool bmpOpen(BmpReadFn rd, void *ctx, uint32_t fileSize, BmpInfo &info, std::string *why);
// dst needs w * h bytes; rowBuf needs info.stride bytes.
bool bmpDecode(BmpReadFn rd, void *ctx, const BmpInfo &info, uint8_t *dst, uint8_t *rowBuf, std::string *why);
