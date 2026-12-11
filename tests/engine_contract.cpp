// Contract checks for the duty-cycle pacing and the idle-reclaim default.
// Pure logic only: no Metal device, no model, no threads. Linked against the
// production engine archive so the policy code under test is the shipped one.
#include "engine/DutyCycle.hpp"
#include "engine/MemoryGovernor.hpp"

#include <cstdint>
#include <iostream>

using splash::engine::dutyPauseMilliseconds;
using splash::engine::dutyWindowWakes;
using splash::engine::kDefaultIdleReclaimPercent;
using splash::engine::kMaxDutyPauseMilliseconds;
using splash::engine::MemoryGovernorSnapshot;
using splash::engine::MemoryPressurePolicy;

namespace {

constexpr uint64_t kGiB = 1024ULL * 1024 * 1024;

int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    std::cerr << "FAIL: " << what << '\n';
    ++failures;
  }
}

MemoryGovernorSnapshot snapshotUsed(uint64_t physicalBytes,
                                    uint64_t availableBytes) {
  MemoryGovernorSnapshot snapshot{};
  snapshot.hostMeasurementValid = true;
  snapshot.hostPhysicalBytes = physicalBytes;
  snapshot.hostAvailableBytes = availableBytes;
  return snapshot;
}

} // namespace

int main() {
  // Duty pause: proportional below the cap, capped above it.
  static_assert(kMaxDutyPauseMilliseconds == 250.0,
                "the duty pause cap is 250 ms");
  check(dutyPauseMilliseconds(0.0, 25.0) == 0.0, "a zero-length command rests zero");
  check(dutyPauseMilliseconds(50.0, 25.0) == 150.0,
        "50 ms at 25% rests 50*75/25 = 150 ms");
  check(dutyPauseMilliseconds(100.0, 50.0) == 100.0,
        "100 ms at 50% rests 100 ms");
  check(dutyPauseMilliseconds(95.0, 25.0) == kMaxDutyPauseMilliseconds,
        "a 95 ms decode command at 25% is capped");
  check(dutyPauseMilliseconds(2000.0, 25.0) == kMaxDutyPauseMilliseconds,
        "a 2 s prefill at 25% is capped");
  check(dutyPauseMilliseconds(100.0, 100.0) == 0.0, "100% never rests");
  check(dutyPauseMilliseconds(100.0, 0.0) == 0.0, "an invalid duty cannot rest");

  // A set duty window wakes the loop unless dispatch is blocked. An elapsed
  // window wakes it too: the loop then polls once with a zero timeout and
  // tick() clears the window at its dispatch gate before running the
  // deferred command, so an expired window cannot spin a core.
  check(dutyWindowWakes(1000.0, false), "a future window wakes the loop");
  check(dutyWindowWakes(500.0, false), "an elapsed window wakes once");
  check(!dutyWindowWakes(0.0, false), "an unset window does not wake");
  check(!dutyWindowWakes(1000.0, true),
        "a held or pressure-paused dispatch ignores the window");
  check(!dutyWindowWakes(0.0, true), "a blocked dispatch ignores the window");

  // Idle reclaim is opt-in. The default never reclaims, however high the
  // host usage and however long the engine idles.
  static_assert(kDefaultIdleReclaimPercent == 0,
                "idle reclaim defaults to off");
  const auto pressured = snapshotUsed(100 * kGiB, 5 * kGiB); // 95% used
  MemoryPressurePolicy defaulted{};
  for (const double now : {0.0, 30'001.0, 600'000.0})
    check(!defaulted.update(pressured, now, false, true).reclaimEmptyKvExtents,
          "the default policy never idle-reclaims");

  // An explicit percentage still reclaims once idle above the watermark,
  // and still refuses below it.
  const MemoryGovernorSnapshot mostlyFree =
      snapshotUsed(100 * kGiB, 80 * kGiB); // 20% used
  MemoryPressurePolicy enabled{60};
  check(!enabled.update(pressured, 0.0, false, true).reclaimEmptyKvExtents,
        "the idle delay applies before the first reclaim");
  check(enabled.update(pressured, 30'001.0, false, true).reclaimEmptyKvExtents,
        "60% idle-reclaims above the watermark once idle");
  check(!enabled.update(mostlyFree, 60'002.0, false, true)
              .reclaimEmptyKvExtents,
        "below the watermark nothing is reclaimed");

  // Turning idle reclaim off must not disable pressure-driven reclaim.
  MemoryGovernorSnapshot warning = pressured;
  warning.pressure = splash::engine::MemoryPressure::Warning;
  check(defaulted.update(warning, 0.0, false, false).reclaimEmptyKvExtents,
        "warning pressure still reclaims with idle reclaim off");

  if (failures) {
    std::cerr << failures << " contract check(s) failed\n";
    return 1;
  }
  std::cout << "engine contract: PASS\n";
  return 0;
}
