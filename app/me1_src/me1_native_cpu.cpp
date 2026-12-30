// ME1-NX (2026-12-30): two routines of the game that made it stutter, natively.
//
// Run 11 (handheld, CPU 1326 MHz) kept the call stacks of every frame over 45 ms (tools/hitch_report.py). Shaders,
// pipelines and the SD card had no part in the stutters of the first shot, the first weapon wheel, ...; two loops had:
//
// - sub_82B5F0E8, ~80 ms each time the game opens a HUD or menu movie for the first time. Scaleform packs the glyphs of
//   the movie's fonts into a texture (sub_82B60B18), and for each one compares every candidate place with every glyph
//   placed so far. me1_rect_packer.h keeps the placed ones as a bitmap: the same places, found by looking at the place.
// - sub_82302410, ~50 ms at each of Unreal's garbage collections (every 30 s, TimeBetweenPurgingPendingKillObjects, and
//   whenever the game asks for one, which it does in a fight). Waiting for memory: me1_gc_mark.h.
//
// Both give what the game's own code gives; tools/tests/native_cpu runs that code (the PowerPC of the user's copy, in a
// small interpreter) and these on the same data and compares.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <vector>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc.h>

#include "me1_gc_mark.h"
#include "me1_rect_packer.h"

REXCVAR_DEFINE_BOOL(me1_native_gc, true, "ME1/CPU",
                    "The reachability pass of the game's garbage collection natively, with prefetches; off = the "
                    "game's own code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_BOOL(me1_native_glyph_packer, true, "ME1/CPU",
                    "The search for a glyph's place in a font texture natively; off = the game's own code")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_82B5FE38);  // the packer's search
REX_EXTERN(__imp__sub_82B5FCB0);  // a rectangle is placed: into the list, and the anchors under it are dropped
REX_EXTERN(__imp__sub_82B5FD60);  // a new anchor
REX_EXTERN(__imp__sub_82B60B18);  // the glyphs of one font texture
REX_EXTERN(__imp__sub_82302410);  // the reachability pass
REX_EXTERN(__imp__sub_82210368);  // TArray::Empty(slack)
REX_EXTERN(__imp__sub_82210A50);  // UClass::StaticClass
REX_EXTERN(__imp__sub_82303830);  // UClass::AssembleReferenceTokenStream

namespace {

using Clock = std::chrono::steady_clock;
double MsSince(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

uint32_t Load(const uint8_t* base, uint32_t va) {
  return __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + va));
}
void Store(uint8_t* base, uint32_t va, uint32_t v) {
  *reinterpret_cast<uint32_t*>(base + va) = __builtin_bswap32(v);
}

// Calls a guest function with up to four integer arguments (r3 to r6); what it returns.
uint32_t Call(PPCFunc* function, PPCContext& ctx, uint8_t* base, uint64_t a, uint64_t b = 0, uint64_t c = 0,
              uint64_t d = 0) {
  PPCRegister* const arguments[] = {&ctx.r3, &ctx.r4, &ctx.r5, &ctx.r6};
  const uint64_t values[] = {a, b, c, d};
  for (int i = 0; i < 4; ++i) arguments[i]->u64 = values[i];
  function(ctx, base);
  return ctx.r3.u32;
}

// Room on the guest's stack for the calls and what is passed to them by address, given back at the end.
class Frame {
 public:
  Frame(PPCContext& ctx, uint8_t* base, uint32_t size) : ctx_(ctx), stack_(ctx.r1.u32) {
    Store(base, stack_ - size, stack_);
    ctx.r1.u64 = stack_ - size;
  }
  ~Frame() { ctx_.r1.u64 = stack_; }
  uint32_t At(uint32_t offset) const { return ctx_.r1.u32 + offset; }

 private:
  PPCContext& ctx_;
  const uint32_t stack_;
};

// Guest function pointers looked up once: the garbage collection calls two virtuals of ~100,000 objects.
class Targets {
 public:
  PPCFunc* Get(uint32_t address) {
    Entry& e = entries_[(address >> 2) & (kEntries - 1)];
    if (e.address != address) {
      e.function = rex::runtime::ResolveIndirectFunction(address);
      e.address = address;
    }
    return e.function;
  }

 private:
  static constexpr uint32_t kEntries = 256;
  struct Entry {
    uint32_t address = 0;
    PPCFunc* function = nullptr;
  };
  Entry entries_[kEntries];
};

// ---- the glyph packer ----

std::mutex g_pack_mutex;  // the game loads movies on its game thread; should another ever do it, it gets the game's code
me1::PackSearch g_pack;
std::atomic<uint32_t> g_pack_searches{0};

}  // namespace

// bool FindPlace(packer, int* x, int* y, int width, int height) [sub_82B5FE38]. Packer: +0 the texture's description
// (virtuals +20 width, +28 height), +20 / +24 the placed rectangles, +36 / +40 the anchors.
REX_HOOK_RAW(sub_82B5FE38) {
  std::unique_lock lock(g_pack_mutex, std::defer_lock);
  if (!REXCVAR_GET(me1_native_glyph_packer) || !lock.try_lock()) {
    __imp__sub_82B5FE38(ctx, base);
    return;
  }
  const uint32_t packer = ctx.r3.u32, out_x = ctx.r4.u32, out_y = ctx.r5.u32;
  const int32_t width = ctx.r6.s32, height = ctx.r7.s32;
  const Frame frame(ctx, base, 208);

  static Targets targets;
  const auto size = [&](uint32_t offset) {
    const uint32_t texture = Load(base, packer);
    return int32_t(Call(targets.Get(Load(base, Load(base, texture) + offset)), ctx, base, texture));
  };
  const int32_t texture_width = size(20), texture_height = size(28);
  g_pack.Sync(base + Load(base, packer + 20), Load(base, packer + 24), texture_width, texture_height);
  g_pack_searches.fetch_add(1, std::memory_order_relaxed);

  me1::PackRect r;
  const bool found =
      me1::PackFind(g_pack, base + Load(base, packer + 36), Load(base, packer + 40), width, height, r);
  if (found) {
    const uint32_t rect = frame.At(96), point = frame.At(80);
    Store(base, rect, uint32_t(r.x1));
    Store(base, rect + 4, uint32_t(r.x2));
    Store(base, rect + 8, uint32_t(r.y1));
    Store(base, rect + 12, uint32_t(r.y2));
    Call(__imp__sub_82B5FCB0, ctx, base, packer, rect);
    const auto anchor = [&](int32_t x, int32_t y) {
      Store(base, point, uint32_t(x));
      Store(base, point + 4, uint32_t(y));
      Call(__imp__sub_82B5FD60, ctx, base, packer, point);
    };
    anchor(r.x1, r.y2);
    anchor(r.x2, r.y1);
    Store(base, out_x, uint32_t(r.x1));
    Store(base, out_y, uint32_t(r.y1));
  }
  ctx.r3.u64 = found ? 1 : 0;
}

// One font texture's glyphs: only timed.
REX_HOOK_RAW(sub_82B60B18) {
  const uint32_t before = g_pack_searches.load(std::memory_order_relaxed);
  const auto start = Clock::now();
  __imp__sub_82B60B18(ctx, base);
  const uint32_t searches = g_pack_searches.load(std::memory_order_relaxed) - before;
  if (searches) REXLOG_INFO("[glyphs] {} glyphs placed and drawn into a font texture in {:.1f} ms", searches, MsSince(start));
}

// ---- the garbage collection ----

namespace {

constexpr uint32_t kObjects = 0x82EC12E0u;        // GObjObjects: the pointers, how many
constexpr uint32_t kFirstCollected = 0x82EAE9E8u;
constexpr uint32_t kPermanentLow = 0x82EAE9F0u;   // and + 4 its end
constexpr uint32_t kObjectsSeen = 0x82EAE950u;    // how many objects the last collection looked at

constexpr uint32_t kPlainPendingKill = 0x822419B8u;  // UObject's virtual at +56: the flag
constexpr uint32_t kNoReferences = 0x823621D0u;      // UObject's at +216: a return and nothing else

struct GcHost {
  PPCContext& ctx;
  uint8_t* base;
  uint32_t array;  // the guest's array the game's AddReferencedObjects add to; + 12 the object being followed

  static Targets& Functions() {
    static Targets t;
    return t;
  }

  uint32_t ObjectList() const { return Load(base, kObjects); }
  uint32_t ObjectCount() const { return Load(base, kObjects + 4); }

  uint32_t PendingKill(uint32_t obj) {
    const uint32_t target = Load(base, Load(base, obj) + 56);
    if (target == kPlainPendingKill)
      return (__builtin_bswap64(*reinterpret_cast<const uint64_t*>(base + obj + 8)) & me1::kGcPendingKill) != 0;
    return Call(Functions().Get(target), ctx, base, obj);
  }
  void BuildTokens(uint32_t cls) { Call(__imp__sub_82303830, ctx, base, cls); }
  bool HasReferences(uint32_t obj) const { return Load(base, Load(base, obj) + 216) != kNoReferences; }
  void AddReferences(uint32_t obj) {
    Store(base, array + 12, obj);
    Call(Functions().Get(Load(base, Load(base, obj) + 216)), ctx, base, obj, array);
  }
  void TakeAdded(std::vector<uint32_t>& work) {
    const uint32_t count = Load(base, array + 4);
    if (!count) return;
    const uint32_t list = Load(base, array);
    for (uint32_t i = 0; i < count; ++i) work.push_back(Load(base, list + i * 4));
    Store(base, array + 4, 0);
  }
};

}  // namespace

// void PerformReachabilityAnalysis(TArray<UObject*>* array, EObjectFlags keep) [sub_82302410]. Its one caller empties
// the array afterwards and then collects what is still marked unreachable.
REX_HOOK_RAW(sub_82302410) {
  if (!REXCVAR_GET(me1_native_gc)) {
    const auto start = Clock::now();
    __imp__sub_82302410(ctx, base);
    REXLOG_INFO("[gc] the game's own reachability pass: {:.1f} ms", MsSince(start));
    return;
  }
  const auto start = Clock::now();
  const uint32_t array = ctx.r3.u32;
  const uint64_t keep = ctx.r4.u64;
  const Frame frame(ctx, base, 240);

  Store(base, kObjectsSeen, 0);
  Store(base, array + 12, 0);
  Call(__imp__sub_82210368, ctx, base, array, 4, 8, Load(base, kObjects + 4) + 2);
  me1::GcGlobals globals;
  globals.class_class = Call(__imp__sub_82210A50, ctx, base, 0);
  globals.first = Load(base, kFirstCollected);
  globals.permanent_low = Load(base, kPermanentLow);
  globals.permanent_high = Load(base, kPermanentLow + 4);
  GcHost host{ctx, base, array};
  me1::GcMark<GcHost> mark(base, globals, host);
  const me1::GcCounts counts = mark.Run(keep);
  Store(base, kObjectsSeen, counts.seen);
  REXLOG_INFO("[gc] reachability {:.1f} ms: {} objects, {} followed ({} by the game's own code), {} references, {} cleared",
              MsSince(start), counts.seen, counts.followed, counts.callbacks, counts.references, counts.cleared);
}
