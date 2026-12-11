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
// event loop: only a window still in the future gates a dispatch that could
// otherwise run, and only while dispatch is not held or pressure-paused. An
// elapsed or unset window, or a blocked dispatch, must not shorten the wake
// up: injecting it collapses the poll timeout to zero and spins a core while
// the engine actually waits on the pause, a memory retry, or a control event.
[[nodiscard]] inline constexpr bool
dutyWindowWakes(double windowMilliseconds, double nowMilliseconds,
                bool dispatchBlocked) noexcept {
  return !dispatchBlocked && windowMilliseconds > nowMilliseconds;
}

} // namespace splash::engine