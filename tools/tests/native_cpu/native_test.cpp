// The native cores of app/me1_src/me1_native_cpu.cpp as a library for native_test.py.
#include <chrono>
#include <cstdio>

#include "../../../app/me1_src/me1_gc_mark.h"
#include "../../../app/me1_src/me1_rect_packer.h"

namespace {
// The guest addresses 0x40000000.. are one buffer.
struct Host {
  uint8_t* base;
  uint32_t list, count, own_code;
  std::vector<uint32_t> added;
  uint32_t L(uint32_t a) const {
    uint32_t v;
    std::memcpy(&v, base + a, 4);
    return __builtin_bswap32(v);
  }
  uint32_t ObjectList() const { return list; }
  uint32_t ObjectCount() const { return count; }
  uint32_t PendingKill(uint32_t obj) const { return (L(obj + 8) >> 29) & 1; }
  void BuildTokens(uint32_t cls) {  // as the test's stand-in for sub_82303830: the "built" flag
    const uint32_t v = __builtin_bswap32(L(cls + 12) | 0x1000);
    std::memcpy(base + cls + 12, &v, 4);
  }
  bool HasReferences(uint32_t obj) const { return L(L(obj) + 216) == own_code; }
  // The test's AddReferencedObjects: a counted list at +640.
  void AddReferences(uint32_t obj) {
    for (uint32_t i = 0, n = L(obj + 640); i < n; ++i) {
      const uint32_t o = L(obj + 644 + i * 4), hi = L(o + 8);
      if (!(hi & 2)) continue;
      const uint32_t v = __builtin_bswap32(hi & ~2u);
      std::memcpy(base + o + 8, &v, 4);
      added.push_back(o);
    }
  }
  void TakeAdded(std::vector<uint32_t>& work) {
    work.insert(work.end(), added.begin(), added.end());
    added.clear();
  }
};
me1::PackSearch g_search;
}  // namespace

extern "C" uint32_t gc_run(uint8_t* memory, uint32_t list, uint32_t count, uint32_t first, uint32_t low, uint32_t high,
                           uint32_t cls, uint64_t keep, uint32_t own_code) {
  Host host{memory - 0x40000000ull, list, count, own_code, {}};
  me1::GcGlobals g{first, low, high, cls};
  me1::GcMark<Host> mark(host.base, g, host);
  return mark.Run(keep).seen;
}

extern "C" int pack_find(const uint8_t* rects, uint32_t rect_count, const uint8_t* anchors, uint32_t anchor_count,
                         int32_t tw, int32_t th, int32_t w, int32_t h, int32_t* out) {
  me1::PackRect r;
  g_search.Sync(rects, rect_count, tw, th);
  if (!me1::PackFind(g_search, anchors, anchor_count, w, h, r)) return 0;
  out[0] = r.x1, out[1] = r.x2, out[2] = r.y1, out[3] = r.y2;
  return 1;
}
