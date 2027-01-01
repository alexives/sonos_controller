#include "art_decode.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <type_traits>
#include <vector>

#include <JPEGDEC.h>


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

// The file as JPEGDEC gets it: only the segments that the picture needs, each
// with a length that fits its kind. Metadata (EXIF, comments) is left out. From
// the first scan on, the data goes through as it is.
class JpegHeader {
 public:
  // Tables, the restart interval and the scan are far shorter.
  static const int MAX_SEGMENT = 1000;
  static const int FILL = 256;
  bool bad = false;

  explicit JpegHeader(const ReadFn &read) : read_(read) {}

  int read(uint8_t *buf, int len) {
    if (this->bad)
      return 0;
    if (this->at_ == this->have_ && this->fill_ > 0) {
      const int n = std::min(len, this->fill_);
      memset(buf, 0, n);
      this->fill_ -= n;
      return n;
    }
    if (this->at_ == this->have_ && this->pass_ == 0 && !this->scan_) {
      const int n = this->next_();
      if (n <= 0)
        return n;
    }
    if (this->at_ < this->have_) {
      const int n = std::min(len, this->have_ - this->at_);
      memcpy(buf, this->start_ + this->at_, n);
      this->at_ += n;
      return n;
    }
    const int n = this->read_(buf, this->scan_ ? len : std::min(len, this->pass_));
    if (n > 0 && !this->scan_)
      this->pass_ -= n;
    return n;
  }

 private:
  // 1 for a byte, 0 at the end, < 0 when the read failed.
  int byte_(uint8_t &b) { return read_full(this->read_, &b, 1); }

  // Goes to the next segment that is passed on, and keeps its first 4 bytes
  // (all of a frame). The first time, that is the 2 bytes of the file and the
  // start of a comment of zeros: JPEGDEC takes a file for bad when it gets
  // less than 256 bytes at the start, which a small one can be without its
  // metadata.
  int next_() {
    int n;
    uint8_t b = 0;
    if (!this->began_) {
      this->began_ = true;
      if ((n = read_full(this->read_, this->start_, 2)) <= 0)
        return n;
      if (n < 2)
        return 0;
      const uint8_t comment[] = {0xFF, 0xFE, (FILL + 2) >> 8, (FILL + 2) & 0xFF};
      memcpy(this->start_ + 2, comment, sizeof comment);
      this->fill_ = FILL;
      this->at_ = 0;
      return this->have_ = 2 + sizeof comment;
    }
    while (true) {
      // As JPEGDEC does, skip what is between the segments.
      do {
        if ((n = this->byte_(b)) <= 0)
          return n;
      } while (b != 0xFF);
      while (b == 0xFF)
        if ((n = this->byte_(b)) <= 0)
          return n;
      const uint8_t marker = b;
      if (marker < 0xC0 || (marker >= 0xD0 && marker <= 0xD9))
        continue;
      uint8_t size[2];
      if ((n = read_full(this->read_, size, 2)) < 2)
        return std::min(n, 0);
      int left = (size[0] << 8 | size[1]) - 2;
      // SOF0 to SOF3, DHT, SOS, DQT and DRI.
      const bool wanted = marker <= 0xC4 || marker == 0xDA || marker == 0xDB || marker == 0xDD;
      if (left < 0 || (wanted && left > MAX_SEGMENT)) {
        this->bad = true;
        return 0;
      }
      if (!wanted) {
        uint8_t skip[128];
        for (; left > 0; left -= n)
          if ((n = this->read_(skip, std::min<int>(sizeof skip, left))) <= 0)
            return n;
        continue;
      }
      this->start_[0] = 0xFF;
      this->start_[1] = marker;
      memcpy(this->start_ + 2, size, 2);
      this->at_ = 0;
      // A frame has 6 bytes and 3 for each of 1 to 4 components. It is read in
      // full and checked.
      if (marker <= 0xC3) {
        uint8_t *frame = this->start_ + 4;
        if (left < 9 || left > MAX_FRAME) {
          this->bad = true;
          return 0;
        }
        if ((n = read_full(this->read_, frame, left)) < left)
          return std::min(n, 0);
        if (left != 6 + 3 * frame[5]) {
          this->bad = true;
          return 0;
        }
        return this->have_ = 4 + left;
      }
      this->pass_ = left;
      this->scan_ = marker == 0xDA;
      return this->have_ = 4;
    }
  }

  static const int MAX_FRAME = 6 + 3 * 4;
  const ReadFn &read_;
  uint8_t start_[4 + MAX_FRAME];
  int at_ = 0, have_ = 0, pass_ = 0, fill_ = 0;
  bool began_ = false, scan_ = false;
};

// What JPEGDEC knows about its place in the file. It has no function for that,
// and its only member is this.
const JPEGIMAGE &state(const JPEGDEC &jpeg) {
  static_assert(std::is_standard_layout_v<JPEGDEC> && sizeof(JPEGDEC) == sizeof(JPEGIMAGE));
  return reinterpret_cast<const JPEGIMAGE &>(jpeg);
}

struct JpegJob {
  const ReadFn *read;
  const JPEGIMAGE *jpeg;
  Target t;
  bool failed = false;
  bool ended = false;  // all of the file was read
  bool average = false;
  bool progressive = false;
  int scale = 1, w = 0, h = 0;  // the size as the decoder gives it
  int rows = 0;                 // from the top, that were drawn over the full width
  std::vector<int16_t> sx, sy;  // output column, row -> source column, row

  // The decoder does not say that a file ends before its picture does: it goes
  // on with what is in its buffer, or draws gray. The file is read ahead of
  // that, so its end alone says nothing.
  bool from_file(const JPEGDRAW &d) const {
    const JPEGIMAGE &s = *this->jpeg;
    if (!this->progressive)
      return !this->ended || s.iVLCOff + static_cast<int>(s.bb.ulBitOff + 7) / 8 <= s.iVLCSize;
    // Drawn after the last scan. The first scans have the mean color of each
    // block, for all the rows; the ones after them only make it sharper. So a
    // row is there when its mean colors are.
    if (s.ucQuantScanned != (1 << s.ucNumComponents) - 1)
      return false;  // a color without a scan
    if (s.iScanStart != 0 || s.cApproxBitsHigh != 0 || s.iScanY >= s.iScanCY)
      return true;
    const int own = s.ucComponentsInScan > 1 ? 1 : std::max<int>(1, s.JPCI[s.ucScanComp].v_samp_factor);
    const int blocks = s.JPCI[0].v_samp_factor / own;  // of the picture, in a row of the scan
    return d.y + d.iHeight <= s.iScanY * blocks * 8 / this->scale;
  }

  // Four of five rows are enough to know an album by.
  bool enough() const { return this->rows * 5 >= this->h * 4; }
};

int32_t jpeg_read(JPEGFILE *f, uint8_t *buf, int32_t len) {
  auto *job = static_cast<JpegJob *>(f->fHandle);
  int n = read_full(*job->read, buf, len);
  if (n < 0) {
    job->failed = true;
    n = 0;
  }
  f->iPos += n;
  if (n < len) {
    f->iSize = f->iPos;  // the size was not known: this is the end
    job->ended = true;
  }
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
  if (!job->from_file(*d))
    return 0;  // ends the decode
  if (d->x + d->iWidthUsed >= job->w)
    job->rows = d->y + d->iHeight;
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
  JpegHeader header(read);
  const ReadFn filtered = [&header](uint8_t *buf, int len) { return header.read(buf, len); };
  JpegJob job{};
  job.read = &filtered;
  job.jpeg = &state(*jpeg);
  job.t = t;
  if (!jpeg->open(&job, INT32_MAX, jpeg_close, jpeg_read, jpeg_seek, jpeg_draw)) {
    error = header.bad ? std::string("bad JPEG header")
                       : "bad JPEG header, error " + std::to_string(jpeg->getLastError());
    return false;
  }
  jpeg->setUserPointer(&job);
  jpeg->setPixelType(RGB565_LITTLE_ENDIAN);
  const int w = jpeg->getWidth(), h = jpeg->getHeight();
  if (w <= 0 || h <= 0) {
    error = "JPEG: no size";
    return false;
  }
  if (w > INT16_MAX || h > INT16_MAX) {  // sx and sy
    error = "JPEG: too large";
    return false;
  }
  // The decoder can give 1/2, 1/4 or 1/8 of the size for much less work.
  int scale = 1, option = 0;
  while (scale < 8 && std::min(w, h) / (scale * 2) >= t.size)
    scale *= 2;
  option = scale == 1 ? 0 : scale;  // JPEG_SCALE_HALF = 2, _QUARTER = 4, _EIGHTH = 8
  job.scale = scale;
  job.w = (w + scale - 1) / scale;
  job.h = (h + scale - 1) / scale;
  job.progressive = jpeg->getJPEGType() == JPEG_MODE_PROGRESSIVE;
  const Crop c(job.w, job.h);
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
  jpeg->close();
  if (job.failed) {
    error = "the download stopped";
    return false;
  }
  // What stands in for the rest of a cut file can be an error too.
  if (!ok && !(job.ended && job.enough())) {
    error = err == JPEG_ERROR_MEMORY ? "no memory for a " + std::to_string(w) + " x " + std::to_string(h) +
                                           (job.progressive ? " progressive JPEG" : " JPEG")
                                     : "JPEG error " + std::to_string(err);
    return false;
  }
  if (!job.enough()) {
    error = "JPEG: the file ends early";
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

  void start(int width, int height) {
    this->w = width;
    this->h = height;
    this->average = std::min(width, height) > this->t.size;
    this->sum.assign(this->t.size * 4, 0);
  }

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

  void pixel(int x, int y, const uint8_t *c) {
    const int size = this->t.size;
    const Crop crop(this->w, this->h);
    const int cx = x - crop.x0, cy = y - crop.y0;
    if (cx < 0 || cy < 0 || cx >= crop.side || cy >= crop.side)
      return;
    auto mix = [&](int ch) {
      const uint32_t back = (this->t.bg >> (16 - 8 * ch)) & 255;
      return (c[ch] * c[3] + back * (255 - c[3])) / 255;
    };
    if (this->average) {
      const int r = cy * size / crop.side;
      if (r != this->row) {
        this->flush();
        this->row = r;
      }
      uint32_t *s = &this->sum[cx * size / crop.side * 4];
      for (int ch = 0; ch < 3; ch++)
        s[ch] += mix(ch);
      s[3]++;
      return;
    }
    // A picture smaller than the output: each pixel fills a block.
    auto first = [&](int v) { return (v * size + crop.side - 1) / crop.side; };
    const uint16_t px = rgb565(mix(0), mix(1), mix(2));
    for (int oy = first(cy); oy < first(cy + 1); oy++)
      for (int ox = first(cx); ox < first(cx + 1); ox++)
        this->t.out[oy * size + ox] = px;
  }
};

bool decode_png(const ReadFn &read, Target &t, std::string &error) {
  PngJob job;
  const PngSink sink{[&](int w, int h) {
                       if (!t.open(error))
                         return false;
                       job.t = t;
                       job.start(w, h);
                       return true;
                     },
                     [&](int x, int y, const uint8_t *c) { job.pixel(x, y, c); }};
  if (!read_png(read, sink, error))
    return false;
  job.flush();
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
