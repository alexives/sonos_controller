#include "art_decode.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <vector>

#include <JPEGDEC.h>
#include <pngle.h>

namespace dial_art_core {

namespace {

// Fills the buffer unless the data ends first.
int read_full(const ReadFn &read, uint8_t *buf, int len) {
  int got = 0;
  while (got < len) {
    int n = read(buf + got, len - got);
    if (n < 0)
      return n;
    if (n == 0)
      break;
    got += n;
  }
  return got;
}

struct Target {
  uint16_t *out;
  int size;
  uint32_t bg;
  const OutFn *get;

  bool open(std::string &error) {
    this->out = (*this->get)();
    if (this->out == nullptr) {
      error = "no memory for the picture";
      return false;
    }
    std::fill(this->out, this->out + this->size * this->size, rgb565(bg >> 16 & 255, bg >> 8 & 255, bg & 255));
    return true;
  }
};

// The square of a w x h picture that shows, and which source pixel each
// output pixel takes.
struct Crop {
  int side, x0, y0;
  Crop(int w, int h) : side(std::min(w, h)), x0((w - side) / 2), y0((h - side) / 2) {}
};

// ---------------------------------------------------------------- JPEG

struct JpegJob {
  const ReadFn *read;
  Target t;
  bool failed = false;
  bool average = false;
  std::vector<int16_t> sx, sy;  // output column, row -> source column, row
};

int32_t jpeg_read(JPEGFILE *f, uint8_t *buf, int32_t len) {
  auto *job = static_cast<JpegJob *>(f->fHandle);
  int n = read_full(*job->read, buf, len);
  if (n < 0) {
    job->failed = true;
    n = 0;
  }
  f->iPos += n;
  if (n < len)
    f->iSize = f->iPos;  // the size was not known: this is the end
  return n;
}

// JPEGDEC only seeks forward, over header segments that it does not use.
int32_t jpeg_seek(JPEGFILE *f, int32_t pos) {
  uint8_t skip[128];
  while (f->iPos < pos && f->iPos < f->iSize)
    jpeg_read(f, skip, std::min<int32_t>(sizeof skip, pos - f->iPos));
  if (f->iPos != pos)
    static_cast<JpegJob *>(f->fHandle)->failed = true;
  return f->iPos;
}

void jpeg_close(void *) {}

int jpeg_draw(JPEGDRAW *d) {
  auto *job = static_cast<JpegJob *>(d->pUser);
  const int size = job->t.size;
  for (int y = 0; y < size; y++) {
    const int sy = job->sy[y] - d->y;
    if (sy < 0 || sy >= d->iHeight)
      continue;
    const uint16_t *row = d->pPixels + sy * d->iWidth;
    const uint16_t *below = sy + 1 < d->iHeight ? row + d->iWidth : row;
    for (int x = 0; x < size; x++) {
      const int sx = job->sx[x] - d->x;
      if (sx < 0 || sx >= d->iWidthUsed)
        continue;
      uint16_t px = row[sx];
      if (job->average) {
        const int right = sx + 1 < d->iWidthUsed ? sx + 1 : sx;
        uint32_t r = 0, g = 0, b = 0;
        for (uint16_t p : {row[sx], row[right], below[sx], below[right]}) {
          r += p >> 11;
          g += (p >> 5) & 63;
          b += p & 31;
        }
        px = (r + 2) / 4 << 11 | (g + 2) / 4 << 5 | (b + 2) / 4;
      }
      job->t.out[y * size + x] = px;
    }
  }
  return 1;
}

bool decode_jpeg(const ReadFn &read, Target &t, std::string &error) {
  // Not new (std::nothrow): with no C++ exceptions (ESP-IDF) that aborts too.
  void *mem = calloc(1, sizeof(JPEGDEC));
  if (mem == nullptr) {
    error = "no memory for the JPEG decoder";
    return false;
  }
  std::unique_ptr<JPEGDEC, void (*)(JPEGDEC *)> jpeg(new (mem) JPEGDEC(), [](JPEGDEC *j) {
    j->~JPEGDEC();
    free(j);
  });
  if (!t.open(error))
    return false;
  JpegJob job{};
  job.read = &read;
  job.t = t;
  if (!jpeg->open(&job, INT32_MAX, jpeg_close, jpeg_read, jpeg_seek, jpeg_draw)) {
    error = "bad JPEG header, error " + std::to_string(jpeg->getLastError());
    return false;
  }
  jpeg->setUserPointer(&job);
  jpeg->setPixelType(RGB565_LITTLE_ENDIAN);
  const int w = jpeg->getWidth(), h = jpeg->getHeight();
  // The decoder can give 1/2, 1/4 or 1/8 of the size for much less work.
  int scale = 1, option = 0;
  while (scale < 8 && std::min(w, h) / (scale * 2) >= t.size)
    scale *= 2;
  option = scale == 1 ? 0 : scale;  // JPEG_SCALE_HALF = 2, _QUARTER = 4, _EIGHTH = 8
  const Crop c((w + scale - 1) / scale, (h + scale - 1) / scale);
  job.average = c.side * 2 >= t.size * 3;
  for (int i = 0; i < t.size; i++) {
    int s = (2 * i + 1) * c.side / (2 * t.size);
    if (job.average && s > 0)
      s--;  // the middle of the 2 x 2 pixels
    job.sx.push_back(c.x0 + s);
    job.sy.push_back(c.y0 + s);
  }
  const int ok = jpeg->decode(0, 0, option);
  const int err = jpeg->getLastError();
  const bool progressive = jpeg->getJPEGType() == JPEG_MODE_PROGRESSIVE;
  jpeg->close();
  if (job.failed) {
    error = "the download stopped";
    return false;
  }
  if (!ok) {
    error = err == JPEG_ERROR_MEMORY ? "no memory for a " + std::to_string(w) + " x " + std::to_string(h) +
                                           (progressive ? " progressive JPEG" : " JPEG")
                                     : "JPEG error " + std::to_string(err);
    return false;
  }
  return true;
}

// ---------------------------------------------------------------- PNG

struct PngJob {
  Target t;
  int w = 0, h = 0;
  bool average = false;
  int row = -1;
  std::vector<uint32_t> sum;  // r, g, b, count for each column of `row`

  void flush() {
    if (this->row < 0 || this->row >= this->t.size)
      return;
    for (int x = 0; x < this->t.size; x++) {
      uint32_t *s = &this->sum[x * 4];
      if (s[3] != 0)
        this->t.out[this->row * this->t.size + x] = rgb565(s[0] / s[3], s[1] / s[3], s[2] / s[3]);
    }
    std::fill(this->sum.begin(), this->sum.end(), 0);
  }
};

void png_init(pngle_t *p, uint32_t w, uint32_t h) {
  auto *job = static_cast<PngJob *>(pngle_get_user_data(p));
  job->w = w;
  job->h = h;
  // Interlaced rows do not come in order, so they cannot be averaged.
  job->average = static_cast<int>(std::min(w, h)) > job->t.size && pngle_get_ihdr(p)->interlace == 0;
}

void png_draw(pngle_t *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t c[4]) {
  auto *job = static_cast<PngJob *>(pngle_get_user_data(p));
  const int size = job->t.size;
  const Crop crop(job->w, job->h);
  const int cx = static_cast<int>(x) - crop.x0, cy = static_cast<int>(y) - crop.y0;
  auto mix = [&](int ch) {
    uint32_t back = (job->t.bg >> (16 - 8 * ch)) & 255;
    return (c[ch] * c[3] + back * (255 - c[3])) / 255;
  };
  if (job->average) {
    if (cx < 0 || cy < 0 || cx >= crop.side || cy >= crop.side)
      return;
    const int row = cy * size / crop.side;
    if (row != job->row) {
      job->flush();
      job->row = row;
    }
    uint32_t *s = &job->sum[cx * size / crop.side * 4];
    for (int ch = 0; ch < 3; ch++)
      s[ch] += mix(ch);
    s[3]++;
    return;
  }
  auto first = [&](int v) { return std::max(0, std::min(size, (v * size + crop.side - 1) / crop.side)); };
  const uint16_t px = rgb565(mix(0), mix(1), mix(2));
  const int x1 = first(cx), x2 = first(cx + w), y2 = first(cy + h);
  for (int oy = first(cy); oy < y2; oy++)
    for (int ox = x1; ox < x2; ox++)
      job->t.out[oy * size + ox] = px;
}

bool decode_png(const ReadFn &read, Target &t, std::string &error) {
  std::unique_ptr<pngle_t, void (*)(pngle_t *)> png(pngle_new(), pngle_destroy);
  if (png == nullptr) {
    error = "no memory for the PNG decoder";
    return false;
  }
  if (!t.open(error))
    return false;
  PngJob job;
  job.t = t;
  job.sum.assign(t.size * 4, 0);
  pngle_set_user_data(png.get(), &job);
  pngle_set_init_callback(png.get(), png_init);
  pngle_set_draw_callback(png.get(), png_draw);
  uint8_t buf[512];
  int have = 0;
  while (true) {
    int n = read(buf + have, sizeof buf - have);
    if (n < 0) {
      error = "the download stopped";
      return false;
    }
    if (n == 0)
      break;
    have += n;
    int fed = pngle_feed(png.get(), buf, have);
    if (fed < 0) {
      error = std::string("PNG: ") + pngle_error(png.get());
      return false;
    }
    have -= fed;
    memmove(buf, buf + fed, have);
    if (fed == 0 && have == static_cast<int>(sizeof buf))
      break;
  }
  job.flush();
  if (job.w == 0) {
    error = "PNG: no picture";
    return false;
  }
  return true;
}

void round_corners(const Target &t, int radius) {
  const uint32_t bg[3] = {(t.bg >> 16) & 255, (t.bg >> 8) & 255, t.bg & 255};
  for (int y = 0; y < radius; y++) {
    for (int x = 0; x < radius; x++) {
      const float dx = radius - x - 0.5f, dy = radius - y - 0.5f;
      const float cover = std::max(0.0f, std::min(1.0f, radius - sqrtf(dx * dx + dy * dy) + 0.5f));
      if (cover >= 1)
        continue;
      const int far_x = t.size - 1 - x, far_y = t.size - 1 - y;
      for (int i : {y * t.size + x, y * t.size + far_x, far_y * t.size + x, far_y * t.size + far_x}) {
        const uint16_t p = t.out[i];
        const uint32_t ch[3] = {(p >> 11) * 255u / 31, ((p >> 5) & 63) * 255u / 63, (p & 31) * 255u / 31};
        uint32_t v[3];
        for (int k = 0; k < 3; k++)
          v[k] = static_cast<uint32_t>(lroundf(ch[k] * cover + bg[k] * (1 - cover)));
        t.out[i] = rgb565(v[0], v[1], v[2]);
      }
    }
  }
}

}  // namespace

bool decode_art(const ReadFn &read, const OutFn &out, int size, int radius, uint32_t background, std::string &error) {
  Target t{nullptr, size, background, &out};
  // The first bytes say what it is: servers send wrong content types.
  uint8_t head[8];
  const int have = read_full(read, head, sizeof head);
  if (have < static_cast<int>(sizeof head)) {
    error = have < 0 ? "the download stopped" : "no picture data";
    return false;
  }
  int used = 0;
  ReadFn all = [&](uint8_t *buf, int len) -> int {
    if (used < have) {
      const int n = std::min(len, have - used);
      memcpy(buf, head + used, n);
      used += n;
      return n;
    }
    return read(buf, len);
  };
  bool ok;
  if (head[0] == 0xFF && head[1] == 0xD8) {
    ok = decode_jpeg(all, t, error);
  } else if (memcmp(head, "\x89PNG", 4) == 0) {
    ok = decode_png(all, t, error);
  } else {
    error = "not a JPEG or PNG";
    return false;
  }
  if (ok)
    round_corners(t, radius);
  return ok;
}

}  // namespace dial_art_core
