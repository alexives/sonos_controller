// Runs the Dial's art decoder on a Mac: decodes each file given, prints the
// result and the peak heap, and writes a sheet of the pictures as a PPM.
//   dialart out.ppm file...
#include <malloc/malloc.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "art_decode.h"

static const int SIZE = 96, COLS = 8;
static const uint32_t BG = 0x0E1433;

int main(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr, "dialart out.ppm file...\n");
    return 2;
  }
  const int n = argc - 2, rows = (n + COLS - 1) / COLS, w = COLS * (SIZE + 8), h = rows * (SIZE + 8);
  std::vector<uint8_t> sheet(w * h * 3);
  for (int i = 0; i < w * h; i++) {
    sheet[i * 3] = BG >> 16;
    sheet[i * 3 + 1] = BG >> 8 & 255;
    sheet[i * 3 + 2] = BG & 255;
  }
  int failed = 0;
  for (int i = 0; i < n; i++) {
    FILE *f = fopen(argv[i + 2], "rb");
    if (f == nullptr)
      return 2;
    std::vector<uint16_t> px(SIZE * SIZE);
    std::string error;
    // Short reads, as a socket gives them.
    int turn = 0;
    bool ok = dial_art_core::decode_art(
        [&](uint8_t *buf, int len) { return (int) fread(buf, 1, std::min(len, 1 + (turn++ * 37) % 700), f); },
        [&] { return px.data(); }, SIZE, 14, BG, error);
    fclose(f);
    failed += !ok;
    printf("%-3d %s %s\n", i, argv[i + 2], ok ? "ok" : error.c_str());
    for (int y = 0; ok && y < SIZE; y++)
      for (int x = 0; x < SIZE; x++) {
        const uint16_t p = px[y * SIZE + x];
        uint8_t *d = &sheet[((i / COLS * (SIZE + 8) + y + 4) * w + i % COLS * (SIZE + 8) + x + 4) * 3];
        d[0] = (p >> 11) * 255 / 31;
        d[1] = ((p >> 5) & 63) * 255 / 63;
        d[2] = (p & 31) * 255 / 31;
      }
  }
  FILE *f = fopen(argv[1], "wb");
  fprintf(f, "P6 %d %d 255\n", w, h);
  fwrite(sheet.data(), 1, sheet.size(), f);
  fclose(f);
  printf("%d of %d decoded\n", n - failed, n);
  return 0;
}
