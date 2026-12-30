// ME1-NX (2026-12-30): the search of Scaleform's rectangle packer, natively (me1_native_cpu.cpp has the hook and why).
// No game or SDK headers, so that the test (tools/tests/native_cpu) builds it alone and compares it with the game's
// own PowerPC code.
#pragma once
#include <cstdint>
#include <cstring>
#include <vector>

namespace me1 {

// The guest's rectangle and anchor, big-endian in memory: a rectangle covers x1 <= x < x2, y1 <= y < y2.
struct PackRect {
  int32_t x1, x2, y1, y2;
};

inline int32_t PackBE(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return int32_t(__builtin_bswap32(v));
}

// The game keeps the placed rectangles in a list and compares a candidate with every one of them. Here they are also
// drawn into a bitmap (one bit a texel), so a candidate is a look at its own rows. The bitmap is only a cache of the
// guest's list: Sync compares the whole list with the copy it was drawn from at every search.
class PackSearch {
 public:
  // The rectangles placed so far (`count` of 16 bytes) and the texture's size.
  void Sync(const uint8_t* rects, uint32_t count, int32_t width, int32_t height) {
    guest_ = rects;
    count_ = count;
    const bool usable = width > 0 && height > 0 && width <= 8192 && height <= 8192;
    if (!usable || width != width_ || height != height_ || count < drawn_ ||
        (drawn_ && std::memcmp(copy_.data(), rects, size_t(drawn_) * 16) != 0)) {
      width_ = width;
      height_ = height;
      stride_ = usable ? (size_t(width) + 63) / 64 : 0;
      bits_.assign(stride_ * size_t(usable ? height : 0), 0);
      copy_.clear();
      drawn_ = 0;
      plain_ = usable;
    }
    if (count > drawn_) {
      copy_.resize(size_t(count) * 16);
      std::memcpy(copy_.data() + size_t(drawn_) * 16, rects + size_t(drawn_) * 16, size_t(count - drawn_) * 16);
    }
    for (; drawn_ < count; ++drawn_) {
      const PackRect r = At(drawn_);
      // An empty or outlying rectangle (the game's packer never places one) is not the same as its texels: the list then.
      if (r.x1 < 0 || r.y1 < 0 || r.x1 >= r.x2 || r.y1 >= r.y2 || r.x2 > width_ || r.y2 > height_) plain_ = false;
      if (plain_) Draw(r);
    }
  }

  // The game's test [sub_82B5F0E8]: inside the texture and touching none of the placed rectangles.
  bool Free(const PackRect& r) const {
    if (r.x2 > width_ || r.y2 > height_) return false;
    if (!plain_ || r.x1 < 0 || r.y1 < 0 || r.x1 >= r.x2 || r.y1 >= r.y2) return FreeByList(r);
    const size_t first = size_t(r.x1) >> 6, last = size_t(r.x2 - 1) >> 6;
    const uint64_t head = ~0ull << (r.x1 & 63), tail = ~0ull >> (63 - ((r.x2 - 1) & 63));
    const uint64_t* row = bits_.data() + size_t(r.y1) * stride_;
    if (first == last) {
      const uint64_t mask = head & tail;
      for (int32_t y = r.y1; y < r.y2; ++y, row += stride_)
        if (row[first] & mask) return false;
      return true;
    }
    for (int32_t y = r.y1; y < r.y2; ++y, row += stride_) {
      uint64_t hit = (row[first] & head) | (row[last] & tail);
      for (size_t w = first + 1; w < last; ++w) hit |= row[w];
      if (hit) return false;
    }
    return true;
  }

 private:
  PackRect At(uint32_t i) const {
    const uint8_t* p = guest_ + size_t(i) * 16;
    return {PackBE(p), PackBE(p + 4), PackBE(p + 8), PackBE(p + 12)};
  }
  bool FreeByList(const PackRect& r) const {
    for (uint32_t i = 0; i < count_; ++i) {
      const PackRect p = At(i);
      if (r.x1 < p.x2 && r.x2 > p.x1 && r.y1 < p.y2 && r.y2 > p.y1) return false;
    }
    return true;
  }
  void Draw(const PackRect& r) {
    const size_t first = size_t(r.x1) >> 6, last = size_t(r.x2 - 1) >> 6;
    const uint64_t head = ~0ull << (r.x1 & 63), tail = ~0ull >> (63 - ((r.x2 - 1) & 63));
    for (int32_t y = r.y1; y < r.y2; ++y) {
      uint64_t* row = bits_.data() + size_t(y) * stride_;
      if (first == last) {
        row[first] |= head & tail;
        continue;
      }
      row[first] |= head;
      for (size_t w = first + 1; w < last; ++w) row[w] = ~0ull;
      row[last] |= tail;
    }
  }

  const uint8_t* guest_ = nullptr;
  uint32_t count_ = 0, drawn_ = 0;
  int32_t width_ = 0, height_ = 0;
  size_t stride_ = 0;
  bool plain_ = false;
  std::vector<uint64_t> bits_;
  std::vector<uint8_t> copy_;
};

// The game's search [sub_82B5FE38] up to the point where it places what it found: the first anchor where a `w` x `h`
// rectangle is free, moved left for as long as it stays free. False: no room.
inline bool PackFind(const PackSearch& search, const uint8_t* anchors, uint32_t count, int32_t w, int32_t h,
                     PackRect& found) {
  const auto add = [](int32_t a, int32_t b) { return int32_t(uint32_t(a) + uint32_t(b)); };
  for (uint32_t i = 0; i < count; ++i) {
    const int32_t x = PackBE(anchors + size_t(i) * 8), y = PackBE(anchors + size_t(i) * 8 + 4);
    PackRect r{x, add(x, w), y, add(y, h)};
    if (!search.Free(r)) continue;
    while (r.x1 > 0) {
      const PackRect left{r.x1 - 1, add(r.x1 - 1, w), r.y1, r.y2};
      if (!search.Free(left)) break;
      r = left;
    }
    found = r;
    return true;
  }
  return false;
}

}  // namespace me1
