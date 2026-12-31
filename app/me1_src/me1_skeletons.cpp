// ME1-NX (2026-12-31): the characters' skeletons: fewer poses for those that are not worth one every frame
// (me1_pose_rate.h), and their memory asked for ahead.
//
// USkeletalMeshComponent::Tick (sub_824C1058) was a quarter of the game thread's work in a fight (run 19's stacks) and 8 ms
// a frame on the Citadel (run 24), most of it UpdateSkelPose (sub_824C5B50) and the transform update after it. The
// animations' own tick is before that and goes on as ever: their time, their notifies (steps, sounds), what they lead to.
//
// How often an actor's skeletons take a pose:
//   - not rendered for a second: every third frame (me1_unseen_pose_every); every second within kNear of the point the
//     camera looks at, whose shadows may be in the picture; every frame within kAtHand.
//   - rendered, but small (me1_small_pose_size): every second frame (me1_small_pose_every). Where it stands and which way
//     it faces is new in every frame all the same.
//   - every frame: all others, and an actor of which a skeleton moves it (root motion) or has physics blended in (it falls).
//
// The engine leaves the pose out by itself for a mesh not rendered for a second, unless bUpdateSkelWhenNotRendered is set,
// and here it is set for all: for those the flag is taken away for the length of the tick. For the small ones the pose
// update does nothing, and neither does the transform update when the actor did not move.
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc.h>

#include "me1_logging.h"
#include "me1_pose_rate.h"
#include "me1_tick.h"

REXCVAR_DEFINE_INT32(me1_unseen_pose_every, 3, "ME1/CPU",
                     "A character out of sight takes a new pose every so many frames (every second at most when it is near); "
                     "1 = every frame, as the game does")
    .range(1, 8)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(me1_small_pose_every, 2, "ME1/CPU",
                     "A character that is small in the picture takes a new pose every so many frames; 1 = every frame, as the "
                     "game does")
    .range(1, 4)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_DOUBLE(me1_small_pose_size, 0.06, "ME1/CPU",
                      "What small is: the radius around it as a part of half the picture's width. 0.06 is a person 20 m away, "
                      "a tenth of the picture high")
    .range(0.0, 0.5)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_824C1058);  // USkeletalMeshComponent::Tick(FLOAT seconds)
REX_EXTERN(__imp__sub_824C5B50);  // USkeletalMeshComponent::UpdateSkelPose(FLOAT seconds, UBOOL face)
REX_EXTERN(__imp__sub_827BF918);  // the point a camera looks at: FVector(camera)

namespace {

// USkeletalMeshComponent (Engine.xxx has the order of the properties, sub_824C5B50 the offsets).
constexpr uint32_t kOwner = 76;
constexpr uint32_t kState = 80;                    // UActorComponent's and UPrimitiveComponent's flags
constexpr uint32_t kAttached = 0x80000000u;        // the transform update after a pose is for these
constexpr uint32_t kMoved = 0x10000000u;           // its transform is to be brought up to date
constexpr uint32_t kLastRender = 608;
constexpr uint32_t kRadius = 412;                  // Bounds.SphereRadius
constexpr uint32_t kSkeletalMesh = 640, kAnimations = 648, kNodes = 652, kMeshObject = 676, kSpaceBases = 684,
                   kLocalAtoms = 696, kRequired = 708, kParent = 720;
constexpr uint32_t kPhysicsWeight = 672;
constexpr uint32_t kFlags = 868;
constexpr uint32_t kUpdateWhenNotRendered = 0x80000000u;
constexpr uint32_t kRootMotion = 1008;             // RootMotionMode, PreviousRMM, PendingRMM, OldPendingRMM: a byte each
constexpr uint8_t kIgnore = 2;                     // RMM_Ignore
constexpr uint32_t kRootRotation = 1016;           // RootMotionRotationMode, a byte; 0: RMRM_Ignore
constexpr uint32_t kComponentSize = 1152;
// AActor
constexpr uint32_t kActorLastRender = 188, kActorLocation = 260;
// ACamera: the view it has, FTPOV: a location, a rotation, the angle across
constexpr uint32_t kView = 524, kViewAngle = 548;

constexpr uint32_t kWorld = 0x82EAEA94u;    // GWorld; + 84 its persistent level, + 60 its actors, the first: AWorldInfo
constexpr uint32_t kTimeSeconds = 740;      // AWorldInfo::TimeSeconds
constexpr float kUnseen = 1.0f;             // seconds, as the engine's own rule
constexpr float kNear = 1500.0f;            // 15 m
constexpr float kAtHand = 500.0f;

uint32_t Load(const uint8_t* base, uint32_t va) {
  return __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + va));
}
void Store(uint8_t* base, uint32_t va, uint32_t v) { *reinterpret_cast<uint32_t*>(base + va) = __builtin_bswap32(v); }
float LoadF(const uint8_t* base, uint32_t va) { return std::bit_cast<float>(Load(base, va)); }

struct Point {
  float x = 0.0f, y = 0.0f, z = 0.0f;
};
Point LoadPoint(const uint8_t* base, uint32_t va) { return {LoadF(base, va), LoadF(base, va + 4), LoadF(base, va + 8)}; }
float Distance(const Point& a, const Point& b) {
  const float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
  return std::sqrt(x * x + y * y + z * z);
}

// The skeletons tick in the same order every frame, and most of what a tick reads was last read a frame ago: it waits for
// the memory line after line (29 % of the tick's own samples were on its first look at the mesh). So while one ticks, the
// lines the next one read in the frame before are asked for. Only asked for: an address that is no longer one is harmless.
class Ahead {
 public:
  void Begin(const uint8_t* base, uint32_t component) {
    if (Entry& last = Of(last_); last.component == last_) last.next = component;
    last_ = component;
    Entry& e = Of(component);
    if (e.component != component) e.component = component, e.next = 0, e.count = 0;
    if (!e.next) return;
    for (uint32_t i = 0; i < kComponentSize; i += 64) Fetch(base + e.next + i);
    const Entry& n = Of(e.next);
    if (n.component != e.next) return;
    for (uint32_t i = 0; i < n.count; ++i) Fetch(base + n.lines[i]);
  }

  // What the tick of `component` read, for the next frame.
  void End(const uint8_t* base, uint32_t component) {
    Entry& e = Of(component);
    if (e.component != component) return;
    e.count = 0;
    const auto add = [&](uint32_t field, std::initializer_list<uint32_t> offsets) {
      if (const uint32_t p = Load(base, component + field))
        for (const uint32_t o : offsets) e.lines[e.count++] = p + o;
    };
    add(kSkeletalMesh, {0, 64, 128, 256});
    add(kMeshObject, {0, 64});
    add(kOwner, {0, 64, 128, 256, 320});
    add(kAnimations, {0, 128, 192});
    add(kSpaceBases, {0, 64, 128, 192});
    add(kLocalAtoms, {0, 64});
    add(kRequired, {0});
    add(kParent, {640, 704});
    add(kNodes, {0});
    if (const uint32_t list = Load(base, component + kNodes))
      for (uint32_t i = 0, n = std::min(Load(base, component + kNodes + 4), 8u); i < n; ++i) {
        const uint32_t node = Load(base, list + 4 * i);
        e.lines[e.count++] = node, e.lines[e.count++] = node + 128;
      }
  }

 private:
  struct Entry {
    uint32_t component = 0, next = 0, count = 0;
    uint32_t lines[41];
  };
  static void Fetch(const uint8_t* p) { __builtin_prefetch(p, 0, 2); }  // into the second level: it is a lot at once
  Entry& Of(uint32_t component) { return entries_[((component >> 4) * 0x9E3779B1u) >> 23]; }

  uint32_t last_ = 0;
  std::array<Entry, 512> entries_{};
};

struct Skeletons {
  me1::PoseRate rate;
  Ahead ahead;
  const uint32_t unseen_every = uint32_t(REXCVAR_GET(me1_unseen_pose_every));
  const uint32_t small_every = uint32_t(REXCVAR_GET(me1_small_pose_every));
  const float small_size = float(REXCVAR_GET(me1_small_pose_size));
  uint32_t tick = 0;            // me1::tick's, the last seen here
  uint32_t looking = 0;         // the mesh whose tick this is: the point sub_827BF918 gives is the camera's
  uint32_t still = 0;           // the mesh whose pose update has nothing to do
  bool detached = false;        // its transform update has nothing to do either
  bool known = false;
  Point focus, eye;             // the camera's
  float angle = 0.0f, reach = 1.0f;  // across the picture, degrees; the tangent of half of it
  // For the log, since the last line.
  uint32_t ticks = 0, frames = 0, unseen = 0, tied = 0, small = 0, waited = 0;
  double ms = 0.0;
};

// The game's thread's: its first tick makes it.
Skeletons& Get() {
  static Skeletons s;
  return s;
}

enum Kind : uint8_t { kFull, kSmall, kOutOfSight };

// How often an actor's skeletons take a pose (above).
uint32_t Every(const Skeletons& s, const uint8_t* base, me1::PoseRate::Actor& a) {
  a.kind = kFull;
  const uint32_t world = Load(base, kWorld);
  const uint32_t level = world ? Load(base, world + 84) : 0;
  const uint32_t actors = level ? Load(base, level + 60) : 0;
  const uint32_t info = actors ? Load(base, actors) : 0;
  if (!info || !s.known) return 1;
  const Point at = LoadPoint(base, a.actor + kActorLocation);
  if (LoadF(base, a.actor + kActorLastRender) < LoadF(base, info + kTimeSeconds) - kUnseen) {
    a.kind = kOutOfSight;
    const float away = Distance(at, s.focus);
    return away > kNear ? s.unseen_every : away > kAtHand ? std::min(s.unseen_every, 2u) : 1;
  }
  if (!(a.radius < s.small_size * s.reach * Distance(at, s.eye))) return 1;
  a.kind = kSmall;
  return s.small_every;
}

}  // namespace

namespace me1::skeletons {
// A line for the log, every 10 s.
std::string Report() {
  Skeletons& s = Get();
  if (!s.frames) return {};
  const double n = s.frames;
  std::string line = fmt::format("a frame: {:.1f} skeletons, {:.2f} ms; {:.1f} not seen for a second, {:.1f} small, {:.1f} moved by "
                                 "their animation or physics; {:.1f} kept their pose; the camera at {:.0f} {:.0f} {:.0f}, {:.0f} "
                                 "degrees",
                                 s.ticks / n, s.ms / n, s.unseen / n, s.small / n, s.tied / n, s.waited / n, s.eye.x, s.eye.y,
                                 s.eye.z, s.angle);
  s.ticks = s.frames = s.unseen = s.small = s.tied = s.waited = 0;
  s.ms = 0.0;
  return line;
}
}  // namespace me1::skeletons

// void USkeletalMeshComponent::Tick(FLOAT seconds) [sub_824C1058]
REX_HOOK_RAW(sub_824C1058) {
  if (!me1::tick::Inside(&ctx)) {
    __imp__sub_824C1058(ctx, base);
    return;
  }
  Skeletons& s = Get();
  if (const uint32_t tick = me1::tick::g_state.ticks; tick != s.tick) {
    s.tick = tick;
    s.rate.NextTick();
    ++s.frames;
  }
  ++s.ticks;
  const bool measure = me1::logging::On();
  const auto from = measure ? me1::tick::Clock::now() : me1::tick::Clock::time_point{};
  const uint32_t component = ctx.r3.u32;
  s.ahead.Begin(base, component);

  bool hide = false;  // take its bUpdateSkelWhenNotRendered away
  s.still = 0, s.detached = false;
  const uint32_t owner = Load(base, component + kOwner);
  me1::PoseRate::Actor* const actor =
      owner ? s.rate.Of(owner, [&](me1::PoseRate::Actor& a) { return Every(s, base, a); }) : nullptr;
  if (actor) {
    const uint8_t* const root = base + component + kRootMotion;
    const bool tied = root[0] != kIgnore || root[1] != kIgnore || root[2] != root[3] || base[component + kRootRotation] != 0 ||
                      LoadF(base, component + kPhysicsWeight) != 0.0f;
    actor->tied_now |= tied;
    actor->now = std::max(actor->now, LoadF(base, component + kRadius));
    s.tied += tied, s.unseen += actor->kind == kOutOfSight, s.small += actor->kind == kSmall;
    if (!tied && s.rate.Waits(*actor) && s.rate.Owe(component, float(ctx.f1.f64))) {
      ++s.waited;
      const uint32_t info = Load(base, Load(base, Load(base, Load(base, kWorld) + 84) + 60));
      hide = LoadF(base, component + kLastRender) < LoadF(base, info + kTimeSeconds) - kUnseen &&
             (Load(base, component + kFlags) & kUpdateWhenNotRendered);
      if (!hide) s.still = component;
    }
  }
  if (hide) Store(base, component + kFlags, Load(base, component + kFlags) & ~kUpdateWhenNotRendered);
  s.looking = component;
  __imp__sub_824C1058(ctx, base);
  s.looking = 0, s.still = 0;
  if (hide) Store(base, component + kFlags, Load(base, component + kFlags) | kUpdateWhenNotRendered);
  if (s.detached) Store(base, component + kState, Load(base, component + kState) | kAttached);
  s.ahead.End(base, component);
  if (measure) s.ms += std::chrono::duration<double, std::milli>(me1::tick::Clock::now() - from).count();
}

// void USkeletalMeshComponent::UpdateSkelPose(FLOAT seconds, UBOOL face) [sub_824C5B50]
REX_HOOK_RAW(sub_824C5B50) {
  if (me1::tick::Inside(&ctx)) {
    Skeletons& s = Get();
    const uint32_t component = ctx.r3.u32;
    if (s.still && s.still == component) {
      s.still = 0;
      // Without a new pose the transform update after it is for an actor that moved.
      const uint32_t state = Load(base, component + kState);
      if ((state & kAttached) && !(state & kMoved)) {
        s.detached = true;
        Store(base, component + kState, state & ~kAttached);
      }
      return;
    }
    if (ctx.f1.f64 > 0.0) ctx.f1.f64 = double(float(ctx.f1.f64) + s.rate.Behind(component));
  }
  __imp__sub_824C5B50(ctx, base);
}

// FVector ACamera::...() const [sub_827BF918]: result in r3's memory. The mesh's tick asks it for its distance.
REX_HOOK_RAW(sub_827BF918) {
  const uint32_t result = ctx.r3.u32, camera = ctx.r4.u32;
  __imp__sub_827BF918(ctx, base);
  if (!me1::tick::Inside(&ctx)) return;
  Skeletons& s = Get();
  if (!s.looking) return;
  s.focus = LoadPoint(base, result);
  s.eye = LoadPoint(base, camera + kView);
  if (const float angle = LoadF(base, camera + kViewAngle); angle != s.angle) {
    s.angle = angle;
    s.reach = std::tan((angle > 1.0f && angle < 170.0f ? angle : 80.0f) * 0.5f * 0.01745329f);
  }
  s.known = true;
}
