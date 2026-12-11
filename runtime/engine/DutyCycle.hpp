#pragma once

namespace splash::engine {

// Duty-cycle pacing behind --gpu-duty-percent. Below 100, each completed
// command is followed by a pause proportional to its wall time so a
// background workload leaves the GPU idle in between.
//
// The pause is capped: a long pause lets the GPU drop its clocks, which
// inflates the next command's wall time and, through the proportional
// formula, the next pause (measured at --gpu-duty-percent 25 in
// docs/QUIET_MODE.md: uncapped, 256 tokens took about 4 minutes). The cap
// breaks that feedback loop. Its price is that commands longer than the cap
// rest proportionally less, so their effective GPU share stays above
// (100 - duty)%. Restoring the exact ratio for long commands would require
// chunking prefill while duty is below 100, which this pacing does not do.

// Longest single pause between commands, in milliseconds.
inline constexpr double kMaxDutyPauseMilliseconds = 250.0;

// Pause after a command that took `wallMilliseconds` at `dutyPercent`
// (caller guarantees 1-99): wall * (100 - duty) / duty, capped at
// kMaxDutyPauseMilliseconds.
[[nodiscard]] inline constexpr double
dutyPauseMilliseconds(double wallMilliseconds, double dutyPercent) noexcept {
  if (dutyPercent < 1.0 || dutyPercent >= 100.0 || wallMilliseconds <= 0.0)
    return 0.0;
  const double proportional =
      wallMilliseconds * (100.0 - dutyPercent) / dutyPercent;
  return proportional < kMaxDutyPauseMilliseconds ? proportional
                                                  : kMaxDutyPauseMilliseconds;
}

// True when the duty window ending at `windowMilliseconds` should wake the
// event loop: a set window wakes it unless dispatch is held or
// pressure-paused, and those states sleep on the request deadlines, resource
// retries and control events instead. An elapsed window wakes the loop too:
// the poll then returns immediately once, tick() clears the window at its
// dispatch gate and runs the deferred command, so an expired window runs the
// work it deferred instead of collapsing the loop into repeated zero-timeout
// polls. Deliberately no comparison against the current time: a tick that
// deferred a dispatch microseconds before the window elapsed would otherwise
// drop the wake-up and stall the deferred command until the next unrelated
// event (the 500 ms pressure timer).
[[nodiscard]] inline constexpr bool
dutyWindowWakes(double windowMilliseconds, bool dispatchBlocked) noexcept {
  return !dispatchBlocked && windowMilliseconds > 0.0;
}

} // namespace splash::engine
