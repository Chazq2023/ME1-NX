// ME1-NX (2026-12-31): the options menu's "Logging": a log on the SD card with what it takes to look into a problem, begun
// and ended while the game runs, so that no test build is needed. See me1_logging.cpp.
#pragma once

#include <atomic>
#include <string>

namespace me1::logging {

inline std::atomic<bool> g_on{false};

// Whether the measurements that only a log needs are made.
inline bool On() { return g_on.load(std::memory_order_relaxed); }

// Once the configuration is read, before the SDK opens its log: me1_logging = true logs from the start.
void AtStart();

// The options menu's Save, on the UI thread. False (and why) when the log could not be opened.
bool Set(bool on, std::string& error);

// The log's first lines: what is running, with which settings.
void Header();

}  // namespace me1::logging
