// Benchmark-only in-process wall timer.
//
// The benchmark loads this module before executing a test and injects the two
// uniquely named procedures around the test source.  steady_clock measures
// elapsed (not CPU) time and is unaffected by wall-clock adjustments.
#include "Singular/libsingular.h"
#include "Singular/mod_lib.h"

#include <chrono>
#include <cstdio>

namespace {

using Clock = std::chrono::steady_clock;

const char kSentinelPrefix[] = "__SNATIVE_BENCH_WALL_D4F09E81_NS__";
const char kSentinelSuffix[] = "__END__";
Clock::time_point started;
bool running = false;

void no_result(leftv result)
{
  result->rtyp = NONE;
  result->data = nullptr;
}

BOOLEAN wall_start(leftv result, leftv)
{
  no_result(result);
  started = Clock::now();
  running = true;
  return FALSE;
}

BOOLEAN wall_stop(leftv result, leftv)
{
  no_result(result);
  if (!running)
  {
    WerrorS("native compiler benchmark wall timer was not started");
    return TRUE;
  }
  const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
      Clock::now() - started).count();
  running = false;
  char text[128];
  std::snprintf(text, sizeof(text), "%s%llu%s", kSentinelPrefix,
                static_cast<unsigned long long>(elapsed), kSentinelSuffix);
  // Deliberately omit a newline: removing the sentinel restores the exact
  // output byte stream even when the preceding command did not end a line.
  PrintS(text);
  return FALSE;
}

} // namespace

extern "C" int SI_MOD_INIT(native_compiler_wall_timer)(SModulFunctions *functions)
{
  functions->iiAddCproc("native_compiler_wall_timer.so",
                        "nativeCompilerBenchmarkWallStart_d4f09e81", FALSE,
                        wall_start);
  functions->iiAddCproc("native_compiler_wall_timer.so",
                        "nativeCompilerBenchmarkWallStop_d4f09e81", FALSE,
                        wall_stop);
  return MAX_TOK;
}
