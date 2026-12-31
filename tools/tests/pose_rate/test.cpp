// Whose pose may wait (app/me1_src/me1_pose_rate.h): c++ -std=c++20 -I app/me1_src test.cpp
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <random>
#include <vector>

#include "me1_pose_rate.h"

int main() {
  int bad = 0;
  const auto must = [&](bool ok, const char* what) { if (!ok) ++bad, std::printf("WRONG: %s\n", what); };
  constexpr float kFrame = 1.0f / 30.0f;

  // 90 actors of one to four skeletons, now near, now small, now out of sight, a few of them moved by their animation for a
  // while: all skeletons of an actor take their poses in the same frames, the time they are given is the time that passed,
  // and the work is even.
  const auto rate = std::make_unique<me1::PoseRate>();
  std::mt19937 rng(1);
  struct Skeleton { uint32_t at; double given = 0, passed = 0; int since = 0; };
  struct One { uint32_t at; std::vector<Skeleton> all; uint32_t every = 3; bool tied = false; int worst = 0; };
  std::vector<One> actors(90);
  for (One& a : actors) {
    a.at = 0xA0000000u + uint32_t(rng() % 0x400000) * 16;
    for (int n = 1 + int(rng() % 4); n; --n) a.all.push_back({0xA8000000u + uint32_t(rng() % 0x400000) * 16});
  }
  double uneven = 0;
  long waits = 0, ticks = 0, apart = 0, tied_waits = 0;
  for (int frame = 0; frame < 6000; ++frame) {
    rate->NextTick();
    int poses = 0;
    double share = 0;  // what they come to with the work spread evenly
    for (One& a : actors) {
      if (rng() % 200 == 0) a.every = 1 + rng() % 3;
      if (rng() % 400 == 0) a.tied = !a.tied;
      int took = 0;
      for (size_t i = 0; i < a.all.size(); ++i) {
        Skeleton& s = a.all[i];
        const bool tied = a.tied && i == 0;  // the body
        s.passed += kFrame, ++ticks;
        me1::PoseRate::Actor* const x = rate->Of(a.at, [&](const me1::PoseRate::Actor&) { return a.every; });
        if (x) x->tied_now |= tied, x->now = std::max(x->now, 100.0f);
        if (x && !tied && rate->Waits(*x) && rate->Owe(s.at, kFrame)) {
          ++waits, a.worst = std::max(a.worst, ++s.since);
          continue;
        }
        s.given += kFrame + rate->Behind(s.at);
        s.since = 0, ++poses, ++took;
      }
      apart += took != 0 && took != int(a.all.size());
      tied_waits += a.tied && took == 0;
      share += double(a.all.size()) / (a.tied ? 1 : a.every);
    }
    if (frame > 20) uneven = std::max(uneven, std::fabs(poses - share));
  }
  double error = 0;
  int worst = 0;
  for (const One& a : actors) {
    worst = std::max(worst, a.worst);
    for (const Skeleton& s : a.all) error = std::max(error, std::fabs(s.given + s.since * kFrame - s.passed));
  }
  std::printf("90 actors, 6000 frames: %.0f %% of the poses waited, at most %.0f more or less in a frame than an even share, at "
              "most %d frames behind, %ld times a part of an actor alone (just tied), time off by %.4f s\n",
              100.0 * waits / ticks, uneven, worst, apart, error);
  must(worst <= 3, "a pose waits two frames at most, three where the rate changes");
  must(error < 0.02, "time is lost or given twice");
  must(waits > ticks / 7 && uneven < 40, "the work is not spread");
  must(apart < 700 && tied_waits == 0, "a head and its body take turns");  // the frame in which the body becomes tied

  // An actor's size is known in its second tick, and its first is a pose. After a while without a word it is new again.
  me1::PoseRate one;
  float seen = -1.0f;
  const auto three = [&](const me1::PoseRate::Actor& a) { seen = a.radius; return 3u; };
  one.NextTick();
  me1::PoseRate::Actor* a = one.Of(0xA1000000u, three);
  must(a && seen < 0 && !one.Waits(*a), "the first tick is not a pose");
  a->now = 90.0f;
  one.NextTick();
  must(one.Of(0xA1000000u, three) && seen == 90.0f, "the size is not kept");
  must(one.Owe(0xA1000040u, 1.0f), "no room");
  for (int i = 0; i < 20; ++i) one.NextTick();
  must(one.Behind(0xA1000040u) == 0.0f, "an old debt is paid to a new object");
  must(one.Behind(0xA2000000u) == 0.0f, "a debt nobody has");
  must(!one.Waits(*one.Of(0xA1000000u, three)), "back after a while: not a pose");
  std::puts(bad ? "pose rate: WRONG" : "pose rate: ok");
  return bad != 0;
}
