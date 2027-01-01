#include "png_small.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <memory>

namespace dial_art_core {

namespace {

struct Free {
  void operator()(void *p) const { free(p); }
};
template<typename T> using Mem = std::unique_ptr<T, Free>;

// calloc, not new: with no C++ exceptions (ESP-IDF) a failed new aborts.
template<typename T> Mem<T> alloc(size_t n = 1) { return Mem<T>(static_cast<T *>(calloc(n, sizeof(T)))); }

const int WINDOW = 32768, PIECE = 8192, PIECES = WINDOW / PIECE;
const int MAX_WIDTH = 4096;
// More than any album art has. Each pixel takes time.
const uint32_t MAX_PIXELS = 4096 * 4096;

uint32_t be32(const uint8_t *p) { return uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

// A canonical Huffman code. Codes of up to FAST bits come from a table, the
// longer ones are found one bit at a time.
struct Huffman {
  static const int FAST = 9;
  uint16_t fast[1 << FAST];  // symbol << 4 | length, 0 = longer or not used
  uint16_t count[16];
  uint16_t symbol[288];

  bool build(const uint8_t *len, int n) {
    memset(this, 0, sizeof *this);
    for (int i = 0; i < n; i++)
      this->count[len[i]]++;
    this->count[0] = 0;
    int left = 1;
    uint16_t offset[16] = {}, code[16] = {};
    for (int l = 1; l < 16; l++) {
      left = left * 2 - this->count[l];
      if (left < 0)
        return false;
      if (l < 15) {
        offset[l + 1] = offset[l] + this->count[l];
        code[l + 1] = (code[l] + this->count[l]) << 1;
      }
    }
    for (int i = 0; i < n; i++) {
      const int l = len[i];
      if (l == 0)
        continue;
      this->symbol[offset[l]++] = i;
      const int c = code[l]++;
      if (l > FAST)
        continue;
      int reversed = 0;  // the stream has the first bit of a code lowest
      for (int b = 0; b < l; b++)
        reversed |= (c >> b & 1) << (l - 1 - b);
      for (int k = reversed; k < 1 << FAST; k += 1 << l)
        this->fast[k] = i << 4 | l;
    }
    return true;
  }
};

class Reader {
 public:
  Reader(const ReadFn &read, const PngSink &sink, std::string &error) : read_(read), sink_(sink), error_(error) {}

  bool run() {
    uint8_t b[13];
    if (!this->raw_(b, 8) || memcmp(b, "\x89PNG\r\n\x1a\n", 8) != 0)
      return this->fail_("bad signature");
    if (!this->chunk_() || this->type_ != 0x49484452 || this->left_ != 13 || !this->raw_(b, 13))
      return this->fail_("bad header");
    const uint32_t w = be32(b), h = be32(b + 4);
    this->depth_ = b[8];
    this->color_ = b[9];
    static const uint8_t CHANNELS[] = {1, 0, 3, 1, 2, 0, 4};
    this->channels_ = this->color_ < 7 ? CHANNELS[this->color_] : 0;
    const bool depth_ok = this->depth_ == 8 || (this->depth_ == 16 && this->color_ != 3) ||
                          ((this->depth_ == 1 || this->depth_ == 2 || this->depth_ == 4) && this->channels_ == 1);
    if (w == 0 || h == 0 || h > 65535 || this->channels_ == 0 || !depth_ok)
      return this->fail_("bad header");
    if (w > MAX_WIDTH)
      return this->fail_("too wide");
    if (w * h > MAX_PIXELS)
      return this->fail_("too large");
    if (b[12] != 0)
      return this->fail_("interlaced");
    this->w_ = w;
    this->h_ = h;
    this->left_ = 0;
    this->row_bytes_ = (w * this->channels_ * this->depth_ + 7) / 8;
    this->step_ = std::max(1, this->channels_ * this->depth_ / 8);

    this->pal_ = alloc<uint8_t>(1024);
    if (this->pal_ == nullptr)
      return this->no_memory_();
    for (int i = 0; i < 256; i++)
      this->pal_.get()[i * 4 + 3] = 255;
    while (true) {
      if (!this->chunk_())
        return this->fail_("no picture");
      if (this->type_ == 0x49444154)  // IDAT
        break;
      const bool plte = this->type_ == 0x504C5445, trns = this->type_ == 0x74524E53 && this->color_ == 3;
      const int n = plte ? 3 : 1;
      for (int i = 0; (plte || trns) && i < 256 && this->left_ >= uint32_t(n); i++) {
        if (!this->raw_(b, n))
          return this->fail_("no picture");
        this->left_ -= n;
        memcpy(this->pal_.get() + i * 4 + (plte ? 0 : 3), b, n);
      }
    }

    for (auto &p : this->window_)
      if ((p = alloc<uint8_t>(PIECE)) == nullptr)
        return this->no_memory_();
    this->lit_ = alloc<Huffman>();
    this->dist_ = alloc<Huffman>();
    this->row_ = alloc<uint8_t>(this->row_bytes_);
    this->above_ = alloc<uint8_t>(this->row_bytes_);
    if (this->lit_ == nullptr || this->dist_ == nullptr || this->row_ == nullptr || this->above_ == nullptr)
      return this->no_memory_();
    if (!this->sink_.start(w, h))
      return false;
    return this->inflate_();
  }

 private:
  bool fail_(const char *why) {
    if (this->error_.empty())
      this->error_ = this->stopped_ ? "the download stopped" : std::string("PNG: ") + why;
    return false;
  }
  bool no_memory_() {
    this->error_ = "no memory for the PNG decoder";
    return false;
  }

  // ---- The file
  int byte_() {
    if (this->at_ == this->have_) {
      const int n = this->read_(this->buf_, sizeof this->buf_);
      this->stopped_ |= n < 0;
      this->at_ = 0;
      this->have_ = std::max(n, 0);
      if (n <= 0)
        return -1;
    }
    return this->buf_[this->at_++];
  }
  bool raw_(uint8_t *out, int n) {
    for (int i = 0; i < n; i++) {
      const int b = this->byte_();
      if (b < 0)
        return false;
      out[i] = b;
    }
    return true;
  }
  // Goes to the next chunk, over what is left of this one and its checksum.
  bool chunk_() {
    if (this->type_ != 0)
      for (uint64_t n = uint64_t(this->left_) + 4; n > 0; n--)
        if (this->byte_() < 0)
          return false;
    uint8_t b[8];
    if (!this->raw_(b, 8))
      return false;
    this->left_ = be32(b);
    this->type_ = be32(b + 4);
    return true;
  }
  // The compressed data runs over all IDAT chunks.
  int data_() {
    while (this->left_ == 0)
      if (this->ended_ || !this->chunk_() || this->type_ != 0x49444154) {
        this->ended_ = true;
        return -1;
      }
    this->left_--;
    return this->byte_();
  }

  // ---- Inflate (RFC 1951)
  // Zeros after the end of the file were used, not only looked at.
  bool cut_() const { return this->bits_ < 8 * this->past_end_; }
  void need_(int n) {
    while (this->bits_ < n) {
      const int b = this->data_();
      if (b < 0)
        this->past_end_++;  // zeros: a code can end before the bits asked for
      this->hold_ |= uint32_t(std::max(b, 0)) << this->bits_;
      this->bits_ += 8;
    }
  }
  int take_(int n) {
    this->need_(n);
    const int v = this->hold_ & ((1u << n) - 1);
    this->hold_ >>= n;
    this->bits_ -= n;
    return v;
  }
  int symbol_(const Huffman &h) {
    this->need_(15);
    const int f = h.fast[this->hold_ & ((1 << Huffman::FAST) - 1)];
    if (f != 0) {
      this->hold_ >>= f & 15;
      this->bits_ -= f & 15;
      return f >> 4;
    }
    int code = 0, first = 0, index = 0;
    for (int l = 1; l < 16; l++) {
      code |= this->hold_ >> (l - 1) & 1;
      const int count = h.count[l];
      if (code - count < first) {
        this->hold_ >>= l;
        this->bits_ -= l;
        return h.symbol[index + code - first];
      }
      index += count;
      first = (first + count) << 1;
      code <<= 1;
    }
    return -1;
  }

  bool tables_(int type) {
    uint8_t len[320] = {};
    if (type == 1) {
      for (int i = 0; i < 288; i++)
        len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
      memset(len + 288, 5, 30);
      return this->lit_->build(len, 288) && this->dist_->build(len + 288, 30);
    }
    const int nlit = this->take_(5) + 257, ndist = this->take_(5) + 1, ncode = this->take_(4) + 4;
    if (nlit > 286 || ndist > 30)
      return false;
    static const uint8_t ORDER[] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    for (int i = 0; i < ncode; i++)
      len[ORDER[i]] = this->take_(3);
    if (!this->lit_->build(len, 19))
      return false;
    memset(len, 0, sizeof len);
    for (int i = 0; i < nlit + ndist;) {
      const int s = this->symbol_(*this->lit_);
      if (s < 0 || this->past_end_ > 4)
        return false;
      if (s < 16) {
        len[i++] = s;
        continue;
      }
      if (s == 16 && i == 0)
        return false;
      const uint8_t v = s == 16 ? len[i - 1] : 0;
      int n = s == 16 ? 3 + this->take_(2) : s == 17 ? 3 + this->take_(3) : 11 + this->take_(7);
      if (i + n > nlit + ndist)
        return false;
      while (n-- > 0)
        len[i++] = v;
    }
    return this->lit_->build(len, nlit) && this->dist_->build(len + nlit, ndist);
  }

  bool inflate_() {
    const int cmf = this->take_(8), flags = this->take_(8);
    if ((cmf & 15) != 8 || (cmf << 8 | flags) % 31 != 0 || (flags & 32) != 0)
      return this->fail_("bad data");
    static const uint16_t LEN[] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                   31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const uint8_t LEN_BITS[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const uint16_t DIST[] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                    193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    // Ends with the last row; what comes after it does not matter.
    for (bool last = false; !last && this->y_ < this->h_;) {
      last = this->take_(1) != 0;
      const int type = this->take_(2);
      if (type == 3)
        return this->fail_("bad data");
      if (type == 0) {
        this->take_(this->bits_ & 7);
        const int n = this->take_(16), check = this->take_(16);
        if ((n ^ check) != 0xFFFF)
          return this->fail_("bad data");
        for (int i = 0; i < n && this->y_ < this->h_; i++) {
          const int b = this->take_(8);
          if (this->cut_())
            return this->fail_("the file ends early");
          if (!this->put_(b))
            return false;
        }
        continue;
      }
      if (!this->tables_(type))
        return this->fail_("bad data");
      while (this->y_ < this->h_) {
        int s = this->symbol_(*this->lit_);
        if (this->cut_())
          return this->fail_("the file ends early");
        if (s < 256) {
          if (s < 0)
            return this->fail_("bad data");
          if (!this->put_(s))
            return false;
          continue;
        }
        if (s == 256)
          break;
        s -= 257;
        if (s >= 29)
          return this->fail_("bad data");
        int n = LEN[s] + this->take_(LEN_BITS[s]);
        const int d = this->symbol_(*this->dist_);
        if (d < 0 || d >= 30)
          return this->fail_("bad data");
        const int back = DIST[d] + this->take_(d < 2 ? 0 : d / 2 - 1);
        if (this->cut_())
          return this->fail_("the file ends early");
        while (n-- > 0 && this->y_ < this->h_) {
          const int from = (this->pos_ - back) & (WINDOW - 1);
          if (!this->put_(this->window_[from / PIECE].get()[from % PIECE]))
            return false;
        }
      }
    }
    return this->y_ == this->h_ || this->fail_("the file ends early");
  }

  // ---- Rows
  bool put_(uint8_t b) {
    this->window_[this->pos_ / PIECE].get()[this->pos_ % PIECE] = b;
    this->pos_ = (this->pos_ + 1) & (WINDOW - 1);
    if (this->col_ < 0) {
      if (b > 4)
        return this->fail_("bad filter");
      this->filter_ = b;
      this->col_ = 0;
      return true;
    }
    const int i = this->col_++;
    uint8_t *row = this->row_.get();
    const int a = i >= this->step_ ? row[i - this->step_] : 0, up = this->above_.get()[i],
              c = i >= this->step_ ? this->above_.get()[i - this->step_] : 0;
    int add = 0;
    if (this->filter_ == 1) {
      add = a;
    } else if (this->filter_ == 2) {
      add = up;
    } else if (this->filter_ == 3) {
      add = (a + up) / 2;
    } else if (this->filter_ == 4) {
      const int pa = abs(up - c), pb = abs(a - c), pc = abs(a + up - 2 * c);
      add = pa <= pb && pa <= pc ? a : pb <= pc ? up : c;
    }
    row[i] = b + add;
    if (this->col_ == this->row_bytes_) {
      this->draw_row_();
      this->row_.swap(this->above_);
      this->col_ = -1;
      this->y_++;
    }
    return true;
  }

  void draw_row_() {
    const uint8_t *row = this->row_.get();
    const int wide = this->depth_ == 16 ? 2 : 1;
    for (int x = 0; x < this->w_; x++) {
      uint8_t px[4] = {0, 0, 0, 255};
      if (this->depth_ < 8) {
        const int bit = x * this->depth_, max = (1 << this->depth_) - 1;
        const int v = row[bit / 8] >> (8 - this->depth_ - bit % 8) & max;
        if (this->color_ == 3)
          memcpy(px, this->pal_.get() + v * 4, 4);
        else
          px[0] = px[1] = px[2] = v * 255 / max;
      } else {
        const uint8_t *p = row + x * this->channels_ * wide;
        if (this->color_ == 3) {
          memcpy(px, this->pal_.get() + p[0] * 4, 4);
        } else if (this->channels_ < 3) {
          px[0] = px[1] = px[2] = p[0];
          if (this->channels_ == 2)
            px[3] = p[wide];
        } else {
          for (int ch = 0; ch < this->channels_; ch++)
            px[ch] = p[ch * wide];
        }
      }
      this->sink_.pixel(x, this->y_, px);
    }
  }

  const ReadFn &read_;
  const PngSink &sink_;
  std::string &error_;
  uint8_t buf_[512];
  int at_ = 0, have_ = 0;
  bool stopped_ = false, ended_ = false;
  uint32_t left_ = 0, type_ = 0;
  uint32_t hold_ = 0;
  int bits_ = 0, past_end_ = 0;
  int w_ = 0, h_ = 0, depth_ = 0, color_ = 0, channels_ = 0, row_bytes_ = 0, step_ = 1;
  int pos_ = 0, col_ = -1, y_ = 0, filter_ = 0;
  Mem<uint8_t> window_[PIECES], row_, above_, pal_;
  Mem<Huffman> lit_, dist_;
};

}  // namespace

bool read_png(const ReadFn &read, const PngSink &sink, std::string &error) { return Reader(read, sink, error).run(); }

}  // namespace dial_art_core
