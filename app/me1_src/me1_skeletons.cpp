// ME1-NX (2026-12-31): characters out of sight take a new pose every third frame (me1_pose_rate.h).
//
// USkeletalMeshComponent::Tick (sub_824C1058) was a quarter of the game thread's work in a fight (run 19's stacks), most of
// it UpdateSkelPose (sub_824C5B50) and the transform update it asks for. The engine leaves both out by itself for a mesh
// that was not rendered for a second, unless bUpdateSkelWhenNotRendered is set, and here it is set for all. So the flag is
// taken away for the length of a tick when the mesh may wait. The animations' own tick is before that and goes on as ever:
// their time, their notifies (steps, sounds), what they lead to.
//
// May wait: not rendered for a second and farther than kNear from the point the camera looks at. Not: a mesh whose
// animation moves its actor (root motion), one with physics blended in (it falls), and those near, whose shadow may be in
// the picture and whom a conversation's next camera may show.
#include <bit>
#include <chrono>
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
                     "A character out of sight and not near takes a new pose every so many frames; 1 = every frame, as the "
                     "game does")
    .range(1, 8)
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REX_EXTERN(__imp__sub_824C1058);  // USkeletalMeshComponent::Tick(FLOAT seconds)
REX_EXTERN(__imp__sub_824C5B50);  // USkeletalMeshComponent::UpdateSkelPose(FLOAT seconds, UBOOL face)
REX_EXTERN(__imp__sub_827BF918);  // the point a camera looks at: FVector(camera)

namespace {

// USkeletalMeshComponent (Engine.xxx has the order of the properties, sub_824C5B50 the offsets).
constexpr uint32_t kBounds = 388;           // Bounds.Origin
constexpr uint32_t kLastRenderTime = 608;
constexpr uint32_t kPhysicsWeight = 672;
constexpr uint32_t kFlags = 868;
constexpr uint32_t kUpdateWhenNotRendered = 0x80000000u;
constexpr uint32_t kRootMotion = 1008;      // RootMotionMode, PreviousRMM, PendingRMM, OldPendingRMM: a byte each
constexpr uint8_t kIgnore = 2;              // RMM_Ignore
constexpr uint32_t kRootRotation = 1016;    // RootMotionRotationMode, a byte; 0: RMRM_Ignore

constexpr uint32_t kWorld = 0x82EAEA94u;    // GWorld; + 84 its persistent level, + 60 its actors, the first: AWorldInfo
constexpr uint32_t kTimeSeconds = 740;      // AWorldInfo::TimeSeconds
constexpr float kUnseen = 1.0f;             // seconds, as the engine's own rule
constexpr float kNear = 1500.0f;            // 15 m

uint32_t Load(const uint8_t* base, uint32_t va) {
  return __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + va));
}
void Store(uint8_t* base, uint32_t va, uint32_t v) { *reinterpret_cast<uint32_t*>(base + va) = __builtin_bswap32(v); }
float LoadF(const uint8_t* base, uint32_t va) { return std::bit_cast<float>(Load(base, va)); }

struct Skeletons {
  me1::PoseRate rate{uint32_t(REXCVAR_GET(me1_unseen_pose_every))};
  uint32_t tick = 0;            // me1::tick's, the last seen here
  bool looking = false;         // inside a mesh's tick: the point sub_827BF918 gives is the camera's
  bool known = false;
  float x = 0.0f, y = 0.0f, z = 0.0f;
  // For the log, since the last line.
  uint32_t ticks = 0, frames = 0, unseen = 0, near = 0, tied = 0, waited = 0;
  double ms = 0.0;
};

// The game's thread's: its first tick makes it.
Skeletons& Get() {
  static Skeletons s;
  return s;
}

bool MayWait(Skeletons& s, const uint8_t* base, uint32_t c) {
  if (!(Load(base, c + kFlags) & kUpdateWhenNotRendered)) return false;
  const uint32_t world = Load(base, kWorld);
  const uint32_t level = world ? Load(base, world + 84) : 0;
  const uint32_t actors = level ? Load(base, level + 60) : 0;
  const uint32_t info = actors ? Load(base, actors) : 0;
  if (!info || !(LoadF(base, c + kLastRenderTime) < LoadF(base, info + kTimeSeconds) - kUnseen)) return false;
  ++s.unseen;
  if (!s.known) return false;
  const float dx = LoadF(base, c + kBounds) - s.x, dy = LoadF(base, c + kBounds + 4) - s.y,
              dz = LoadF(base, c + kBounds + 8) - s.z;
  if (!(dx * dx + dy * dy + dz * dz > kNear * kNear)) {
    ++s.near;
    return false;
  }
  const uint8_t* const root = base + c + kRootMotion;
  if (root[0] != kIgnore || root[1] != kIgnore || root[2] != root[3] || base[c + kRootRotation] != 0 ||
      LoadF(base, c + kPhysicsWeight) != 0.0f) {
    ++s.tied;
    return false;
  }
  return true;
}

}  // namespace

namespace me1::skeletons {
// A line for the log, every 10 s.
std::string Report() {
  Skeletons& s = Get();
  if (!s.frames) return {};
  const double n = s.frames;
  std::string line = fmt::format("a frame: {:.1f} skeletons, {:.2f} ms; {:.1f} not seen for a second ({:.1f} of them near, "
                                 "{:.1f} moved by their animation or physics), {:.1f} kept their pose",
                                 s.ticks / n, s.ms / n, s.unseen / n, s.near / n, s.tied / n, s.waited / n);
  s.ticks = s.frames = s.unseen = s.near = s.tied = s.waited = 0;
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
  const bool wait = MayWait(s, base, component) && s.rate.Wait(component, float(ctx.f1.f64));
  if (wait) {
    ++s.waited;
    Store(base, component + kFlags, Load(base, component + kFlags) & ~kUpdateWhenNotRendered);
  }
  s.looking = true;
  __imp__sub_824C1058(ctx, base);
  s.looking = false;
  if (wait) Store(base, component + kFlags, Load(base, component + kFlags) | kUpdateWhenNotRendered);
  if (measure) s.ms += std::chrono::duration<double, std::milli>(me1::tick::Clock::now() - from).count();
}

// void USkeletalMeshComponent::UpdateSkelPose(FLOAT seconds, UBOOL face) [sub_824C5B50]
REX_HOOK_RAW(sub_824C5B50) {
  if (ctx.f1.f64 > 0.0 && me1::tick::Inside(&ctx))
    ctx.f1.f64 = double(float(ctx.f1.f64) + Get().rate.Behind(ctx.r3.u32));
  __imp__sub_824C5B50(ctx, base);
}

// FVector ACamera::...() const [sub_827BF918]: result in r3's memory. The mesh's tick asks it for its distance.
REX_HOOK_RAW(sub_827BF918) {
  const uint32_t result = ctx.r3.u32;
  __imp__sub_827BF918(ctx, base);
  if (!me1::tick::Inside(&ctx)) return;
  Skeletons& s = Get();
  if (!s.looking) return;
  s.x = LoadF(base, result);
  s.y = LoadF(base, result + 4);
  s.z = LoadF(base, result + 8);
  s.known = true;
}
