// ME1-NX (2026-12-31): how often a character nobody sees takes a new pose.
//
// The game's skeletal meshes have Unreal's bUpdateSkelWhenNotRendered on, all of them: bodies, heads, hair, weapons, of
// everyone in the levels that are loaded, get new bones every frame, seen or not. On the Citadel that is a crowd behind
// walls (70 to 86 % of what the game asks the GPU about is hidden). me1_skeletons.cpp says which of them may wait; here is
// whose turn it is and how much time each is behind (its face and sounds go by the time a pose update is given).
#pragma once

#include <array>
#include <cstdint>

namespace me1 {

class PoseRate {
 public:
  explicit PoseRate(uint32_t every) : every_(every) {}

  void NextTick() { ++tick_; }

  // A tick of `component`, `seconds` long, that may wait: whether it does. One of `every` does not.
  bool Wait(uint32_t component, float seconds) {
    if (every_ < 2) return false;
    Entry& e = entries_[Slot(component)];
    if (e.component != component) {
      if (e.component && tick_ - e.tick < kForgotten) return false;  // another one's: this one gets every pose
      e = {component, tick_, Mix(component) % every_, 0.0f};         // not all in the same frame
    } else if (tick_ - e.tick >= kForgotten) {
      e.seconds = 0.0f;
    }
    e.tick = tick_;
    if (++e.waited >= every_) {
      e.waited = 0;
      return false;
    }
    e.seconds += seconds;
    return true;
  }

  // The time the pose of `component` is behind, now made up for.
  float Behind(uint32_t component) {
    Entry& e = entries_[Slot(component)];
    if (e.component != component) return 0.0f;
    const float seconds = tick_ - e.tick < kForgotten ? e.seconds : 0.0f;
    e.seconds = 0.0f;
    return seconds;
  }

 private:
  static constexpr uint32_t kForgotten = 8;  // ticks without a word: gone, seen again, or another object at the address

  struct Entry {
    uint32_t component = 0, tick = 0, waited = 0;
    float seconds = 0.0f;
  };

  static uint32_t Mix(uint32_t v) { return ((v >> 4) * 0x9E3779B1u) >> 7; }
  static uint32_t Slot(uint32_t v) { return (((v >> 4) * 0x9E3779B1u) >> 20) & 4095; }

  const uint32_t every_;
  uint32_t tick_ = kForgotten;
  std::array<Entry, 4096> entries_{};
};

}  // namespace me1
