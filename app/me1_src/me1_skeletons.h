// ME1-NX (2026-12-31): me1_skeletons.cpp's outside.
#pragma once
#include <cstdint>
#include <string>

namespace me1::skeletons {
std::string Report();  // a line for the log, every 10 s
// UE3's rendering thread: the picture of the game's frame `frame` is taken from here.
void SeenFrom(float x, float y, float z, uint64_t frame);
}  // namespace me1::skeletons
