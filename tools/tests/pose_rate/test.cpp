// Whose pose may wait (app/me1_src/me1_pose_rate.h): c++ -std=c++20 -I app/me1_src test.cpp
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

  // 300 skeletons, each unseen most of the time: the time their poses are given is the time that passed, none is more than
  // two frames behind, and the work is even.
  const auto rate = std::make_unique<me1::PoseRate>(3);
  std::mt19937 rng(1);
  struct One { uint32_t at; double given = 0, passed = 0; int since = 0, worst = 0; bool unseen = true; };
  std::vector<One> all(300);
  for (size_t i = 0; i < all.size(); ++i) all[i].at = 0xA0000000u + uint32_t(rng() % 0x400000) * 16;
  double uneven = 0;
  long waits = 0;
  for (int frame = 0; frame < 3000; ++frame) {
    rate->NextTick();
    int poses = 0;
    double share = 0;  // what they come to with the work spread evenly
    for (One& o : all) {
      if (rng() % 200 == 0) o.unseen = !o.unseen;
      o.passed += kFrame;
      share += o.unseen ? 1.0 / 3 : 1.0;
      if (o.unseen && rate->Wait(o.at, kFrame)) {
        ++waits, o.worst = std::max(o.worst, ++o.since);
        continue;
      }
      o.given += kFrame + rate->Behind(o.at);
      o.since = 0, ++poses;
    }
    if (frame > 20) uneven = std::max(uneven, std::fabs(poses - share));
  }
  double error = 0;
  int worst = 0;
  for (const One& o : all) error = std::max(error, std::fabs(o.given + o.since * kFrame - o.passed)), worst = std::max(worst, o.worst);
  std::printf("300 skeletons, 3000 frames: %.0f %% of the poses waited, at most %.0f more or less in a frame than an even "
              "share, at most %d frames behind, time off by %.4f s\n", 100.0 * waits / 900000, uneven, worst, error);
  must(worst == 2, "a pose waits two frames at most");
  must(error < 0.01, "time is lost or given twice");
  must(waits > 200000 && uneven < 35, "the work is not spread");

  // Another object at an address, long after: nothing is owed. And 1 turns it off.
  me1::PoseRate one(3), off(1);
  one.NextTick();
  int waited = 0;
  for (int i = 0; i < 2; ++i) waited += one.Wait(0xA1000000u, 1.0f), one.NextTick();
  must(waited >= 1, "nothing waits");
  for (int i = 0; i < 20; ++i) one.NextTick();
  must(one.Behind(0xA1000000u) == 0.0f, "an old debt is paid to a new object");
  must(one.Behind(0xA2000000u) == 0.0f, "a debt nobody has");
  must(!off.Wait(0xA1000000u, 1.0f) && !off.Wait(0xA1000000u, 1.0f), "1 is every frame");
  std::puts(bad ? "pose rate: WRONG" : "pose rate: ok");
  return bad != 0;
}
