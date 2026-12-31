// ME1-NX (2026-12-31): the options menu's "Logging" (the user: "we should also add a yes/no toggle for logging in the
// L + R + minus menu - that way ... if i need to debug further it wont require an extra build").
//
// On: logs/me1_NNN.log beside the NRO (the SDK's StartFileLog), and the measurements a log is for:
//   - [tick]: what the frames of the game's own thread were spent on (me1_tick.cpp);
//   - [spike]: the threads that were busy in a frame over 45 ms (me1_frame_diag.cpp);
//   - "GPU profile": the GPU's time by pass and pixel shader, every 10 s, from one frame a second (renut_gpu_profile with
//     banjo_renut_diag_gpu_shaders);
//   - [input]: each time ZL was let go.
// Off (a release's default): no file, none of these. The choice is me1_logging in me1.toml, so it also holds for the next
// start, whose log then has the start-up too.
//
// Detailed: On, and the stack sampler (sdk/src/ui/switch_perf.cpp): in which of the game's functions its thread is, every
// millisecond, for tools that say what a place in the game spends its time on. It makes stutters of its own (80 to 90 ms
// every 10 s) and writes ~10 MB, so it is not kept: the next start has On.
#include "me1_logging.h"

#include <filesystem>

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/platform.h>

#include "renut_engine/gpu/banjo_renut_tuning.h"

#if __has_include("me1_build_stamp.h")
#include "me1_build_stamp.h"  // written by tools/mac/build_switch.sh
#endif

REXCVAR_DEFINE_BOOL(me1_logging, false, "ME1",
                    "Write a log with measurements to logs/ on the SD card, to look into a problem (the options menu, "
                    "L+R+Minus)");

REXCVAR_DECLARE(int32_t, me1_renut_shadow_quality);
REXCVAR_DECLARE(int32_t, sa2_render_height_handheld);
REXCVAR_DECLARE(int32_t, sa2_render_height_docked);
REXCVAR_DECLARE(bool, me1_dynamic_resolution);
REXCVAR_DECLARE(bool, me2_renut_fxaa);
REXCVAR_DECLARE(double, renut_gpu_profile);

#if REX_PLATFORM_SWITCH
extern "C" void RexSwitchPerfRecordStacks(bool on);  // sdk/src/ui/switch_perf.cpp
#endif

namespace me1::logging {

namespace {

bool g_detailed = false;  // the UI thread's

void Measure(bool on) {
  // A number of seconds from me1.toml stays; 0 is off.
  static const double from_toml = REXCVAR_GET(renut_gpu_profile);
  rex::cvar::SetFlagByName("renut_gpu_profile", on && from_toml <= 0.0 ? "10" : std::to_string(from_toml));
  banjo::renut_gpu::SetDiagGpuShaders(on);
  rex::cvar::SetFlagByName("input_diag_triggers", on ? "true" : "false");
  g_on.store(on, std::memory_order_relaxed);
}

bool SetLog(bool on, std::string& error) {
  if (on == On())
    return true;
  if (on) {
    const auto folder = rex::filesystem::GetExecutableFolder() / "logs";
    if (!rex::StartFileLog(folder.string(), "me1", error))
      return false;
    Measure(true);
    REXLOG_INFO("[me1] logging begins here: turned on in the options menu");
    Header();
  } else {
    REXLOG_INFO("[me1] logging ends here: turned off in the options menu");
    Measure(false);
    rex::StopFileLog();
  }
  return true;
}

}  // namespace

void AtStart() {
  if (!REXCVAR_GET(me1_logging))
    return;
  rex::cvar::SetFlagByName("log_to_file", "true");  // the SDK opens the file
  Measure(true);
}

bool Detailed() { return g_detailed; }

bool Set(bool on, bool detailed, std::string& error) {
  if (on && !SetLog(true, error))
    return false;
  detailed = detailed && on;
  if (detailed != g_detailed) {
    g_detailed = detailed;
#if REX_PLATFORM_SWITCH
    // The game's own thread, the engine's drawing and the renderer's: which of them a slow frame waits for changes.
    rex::cvar::SetFlagByName("switch_profile_stacks_always", "X82216EF0,X8239D820,renut render thread");
    RexSwitchPerfRecordStacks(detailed);
#endif
    REXLOG_INFO("[me1] the stacks of the game's thread: {}", detailed ? "recorded from here, logs/rex" : "no longer recorded");
  }
  return on || SetLog(false, error);
}

void Header() {
#if defined(ME1_BUILD_STAMP)
  REXLOG_INFO("[me1] build stamp {}", ME1_BUILD_STAMP);
#else
  REXLOG_INFO("[me1] build stamp: none (not a build script build)");
#endif
  REXLOG_INFO("[me1] settings: shadows {}, handheld {}p, TV {}p, FXAA {}, dynamic resolution {}",
              REXCVAR_GET(me1_renut_shadow_quality) == 1 ? "low" : "normal", REXCVAR_GET(sa2_render_height_handheld),
              REXCVAR_GET(sa2_render_height_docked), REXCVAR_GET(me2_renut_fxaa) ? "on" : "off",
              REXCVAR_GET(me1_dynamic_resolution) ? "on" : "off");
}

}  // namespace me1::logging
