// ME1-NX (2026-12-30): the reachability pass of Unreal's garbage collection, natively (me1_native_cpu.cpp has the hook
// and why). No game or SDK headers, so that the test (tools/tests/native_cpu) builds it alone and compares it with the
// game's own PowerPC code.
//
// WHAT THE GAME DOES [sub_82302410(array, keep flags)], from its code
//   Every object after the ones that are never collected is marked unreachable, except the root set and those with the
//   keep flags, which go into the array. Then, for each object in the array: its virtual AddReferencedObjects (which adds
//   to the array), and every reference its class's token stream names; one that was still marked unreachable loses the
//   mark and joins the array. A reference to an object that is pending kill is set to null instead.
//   The result does not depend on the order in which the objects are followed.
//
// WHAT IS DIFFERENT HERE
//   Nearly all of its time is waiting for memory: each reference is a look at another object. The 360's code has
//   prefetches (dcbt) for that, which the recompiled code does not. Here an object is taken off the list a few steps
//   before it is followed and a reference is looked at a few steps after it was read, with a prefetch in between.
#pragma once
#include <cstdint>
#include <cstring>
#include <vector>

namespace me1 {

struct GcGlobals {
  uint32_t first;                           // the first one that can be collected
  uint32_t permanent_low, permanent_high;   // the permanent pool: never followed (both ends included)
  uint32_t class_class;                     // the UClass of UClass itself
};

struct GcCounts {
  uint32_t seen = 0, followed = 0, references = 0, cleared = 0, callbacks = 0;
};

constexpr uint64_t kGcRootSet = 1ull << 14;
constexpr uint64_t kGcTokensBuilt = 1ull << 12;
constexpr uint64_t kGcUnreachable = 1ull << 33;
constexpr uint64_t kGcPendingKill = 1ull << 61;

// Host:
//   uint32_t ObjectList(), ObjectCount()  GObjObjects as it is now: guest address of the pointers, how many
//   uint32_t PendingKill(obj)          the object's virtual at +56
//   void BuildTokens(cls)              sub_82303830: a class's token stream, made at its first collection
//   bool HasReferences(obj)            false when the virtual at +216 is the empty one, which is then not called
//   void AddReferences(obj)            the virtual at +216; what it added comes back through TakeAdded
//   void TakeAdded(std::vector<uint32_t>&)
template <class Host>
class GcMark {
 public:
  GcMark(uint8_t* base, const GcGlobals& g, Host& host) : base_(base), g_(g), host_(host) {}

  GcCounts Run(uint64_t keep) {
    Roots(keep);
    host_.TakeAdded(work_);
    for (;;) {
      // Objects taken off the list wait in `next` while their memory is fetched.
      while (next_count_ < kObjectsAhead && !work_.empty()) {
        const uint32_t obj = work_.back();
        work_.pop_back();
        FetchObject(obj);
        next_[(next_first_ + next_count_++) % kObjectsAhead] = obj;
      }
      if (!next_count_) {
        // The last references still waiting can bring more objects.
        while (refs_count_) LookAtOldest();
        if (work_.empty()) break;
        continue;
      }
      const uint32_t obj = next_[next_first_];
      next_first_ = (next_first_ + 1) % kObjectsAhead;
      --next_count_;
      Follow(obj);
    }
    return counts_;
  }

 private:
  static constexpr uint32_t kObjectsAhead = 6;
  static constexpr uint32_t kRefsAhead = 16;
  static constexpr uint32_t kRootsAhead = 12;

  uint32_t L32(uint32_t a) const {
    uint32_t v;
    std::memcpy(&v, base_ + a, 4);
    return __builtin_bswap32(v);
  }
  void S32(uint32_t a, uint32_t v) {
    v = __builtin_bswap32(v);
    std::memcpy(base_ + a, &v, 4);
  }
  uint64_t Flags(uint32_t obj) const {
    uint64_t v;
    std::memcpy(&v, base_ + uint32_t(obj + 8), 8);
    return __builtin_bswap64(v);
  }
  void SetFlags(uint32_t obj, uint64_t v) {
    v = __builtin_bswap64(v);
    std::memcpy(base_ + uint32_t(obj + 8), &v, 8);
  }
  void Fetch(uint32_t a) const { __builtin_prefetch(base_ + a, 0, 3); }

  void Roots(uint64_t keep) {
    // The count is read again after every object, as the game does: building a class's tokens can make objects.
    for (int32_t i = int32_t(g_.first); i < int32_t(host_.ObjectCount()); ++i) {
      const uint32_t list = host_.ObjectList();
      if (i + int32_t(kRootsAhead) < int32_t(host_.ObjectCount())) {
        if (const uint32_t ahead = L32(list + uint32_t(i + int32_t(kRootsAhead)) * 4)) {
          __builtin_prefetch(base_ + uint32_t(ahead + 8), 1, 3);
        }
      }
      const uint32_t obj = L32(list + uint32_t(i) * 4);
      if (!obj) continue;
      ++counts_.seen;
      uint64_t flags = Flags(obj);
      bool reachable = (flags & kGcRootSet) != 0;
      if (!reachable) {
        if (host_.PendingKill(obj)) {
          flags = Flags(obj) | kGcPendingKill;
          SetFlags(obj, flags);
        } else {
          flags = Flags(obj);
        }
        reachable = ((flags & keep) != 0 || keep == ~0ull) && !(flags & kGcPendingKill);
      }
      if (reachable)
        work_.push_back(obj);
      else
        SetFlags(obj, flags | kGcUnreachable);
      if (L32(obj + 52) == g_.class_class && !(Flags(obj) & kGcTokensBuilt)) host_.BuildTokens(obj);
    }
  }

  // The lines of an object that will be read: its head, and those its class's top-level references are in.
  void FetchObject(uint32_t obj) const {
    Fetch(obj);
    Fetch(obj + 64);
    const uint32_t cls = L32(obj + 52);
    const uint32_t tokens = L32(cls + 352);
    uint32_t line = ~0u;
    for (uint32_t i = 0; i < 24; ++i) {
      const uint32_t token = L32(tokens + i * 4), type = (token >> 16) & 0xFF;
      if (type == 6) break;
      const uint32_t at = obj + (token & 0xFFFF);
      if ((at >> 6) != line) {
        line = at >> 6;
        Fetch(at);
      }
      if (type == 4) i += 2;  // its two words: the size of an element, where to go on when the array is empty
      if (type == 5) break;
    }
  }

  struct Reference {
    uint32_t slot, obj, kind;  // kind: the token's type (3 = an array's element)
  };

  bool Permanent(uint32_t obj) const { return obj >= g_.permanent_low && obj <= g_.permanent_high; }

  void Read(uint32_t slot, uint32_t kind) {
    const uint32_t obj = L32(slot);
    if (!obj || Permanent(obj)) return;
    __builtin_prefetch(base_ + uint32_t(obj + 8), 1, 3);
    if (refs_count_ == kRefsAhead) LookAtOldest();
    refs_[(refs_first_ + refs_count_++) % kRefsAhead] = {slot, obj, kind};
  }

  void LookAtOldest() {
    const Reference r = refs_[refs_first_];
    refs_first_ = (refs_first_ + 1) % kRefsAhead;
    --refs_count_;
    ++counts_.references;
    const uint64_t flags = Flags(r.obj);
    if (r.kind != 2 && (flags & kGcPendingKill)) {
      S32(r.slot, 0);
      if (r.kind == 7) {  // a delegate: the function's name goes with the object
        S32(r.slot + 4, 0);
        S32(r.slot + 8, 0);
      }
      ++counts_.cleared;
    } else if (flags & kGcUnreachable) {
      SetFlags(r.obj, flags & ~kGcUnreachable);
      work_.push_back(r.obj);
    }
  }

  struct Level {
    uint32_t data, stride;
    int32_t left;
    uint32_t start;
  };

  void Follow(uint32_t obj) {
    ++counts_.followed;
    if (host_.HasReferences(obj)) {
      // The game's own code reads the objects' memory and marks: nothing of ours may still be waiting.
      while (refs_count_) LookAtOldest();
      ++counts_.callbacks;
      host_.AddReferences(obj);
      host_.TakeAdded(work_);
    }
    const uint32_t tokens = L32(L32(obj + 52) + 352);
    Level* level = levels_;
    *level = {obj, 0, -1, ~0u};
    uint32_t data = obj, at = 0, returns = 0;
    for (;;) {
      for (uint32_t k = 0; k < returns; ++k) {
        if (--level->left > 0) {
          data = level->data += level->stride;
          at = level->start;
          break;
        }
        --level;
        data = level->data;
      }
      const uint32_t token = L32(tokens + at++ * 4);
      const uint32_t type = (token >> 16) & 0xFF, where = data + (token & 0xFFFF);
      switch (type) {
        case 1:
        case 2:
        case 7:
          returns = token >> 24;
          Read(where, type);
          break;
        case 3: {
          returns = token >> 24;
          const uint32_t list = L32(where);
          const int32_t count = int32_t(L32(where + 4));
          for (int32_t j = 0; j < count; ++j) {
            if (!(j & 15)) Fetch(list + uint32_t(j) * 4 + 128);
            Read(list + uint32_t(j) * 4, 3);
          }
          break;
        }
        case 4: {
          const uint32_t stride = L32(tokens + at * 4), skip = L32(tokens + (at + 1) * 4);
          const int32_t count = int32_t(L32(where + 4));
          ++level;
          *level = {L32(where), stride, count, at + 2};
          data = level->data;
          if (count != 0) {
            Fetch(data);
            Fetch(data + 64);
            at += 2;
            returns = 0;
          } else {
            const uint32_t to = (skip + at + 1) & 0xFFFFFF;
            returns = (L32(tokens + (to - 1) * 4) >> 24) - (skip >> 24);
            at = to;
          }
          break;
        }
        case 5:
          ++level;
          *level = {data, L32(tokens + at * 4), int32_t(L32(tokens + (at + 1) * 4)), at + 2};
          at += 2;
          returns = 0;
          break;
        case 6:
          return;
        default:
          break;  // as in the game: the number of levels to leave stays what it was
      }
    }
  }

  uint8_t* base_;
  const GcGlobals g_;
  Host& host_;
  GcCounts counts_;
  std::vector<uint32_t> work_;
  uint32_t next_[kObjectsAhead] = {};
  uint32_t next_first_ = 0, next_count_ = 0;
  Reference refs_[kRefsAhead] = {};
  uint32_t refs_first_ = 0, refs_count_ = 0;
  Level levels_[132] = {};
};

}  // namespace me1
