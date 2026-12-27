// Known-bad input of failure_dropped.query: each marked line drops a failure
// that its signature allows, in a form [[nodiscard]] lets pass.
#include <signal.h>
#include <time.h>
#include <unistd.h>

#include <ctime>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace bedrock {
template <typename T>
void LogIfFailed(const T &, std::string_view);
}  // namespace bedrock

absl::Status Fetch();
using Outcome = absl::Status;
Outcome Fetched();
absl::StatusOr<timespec> ClockOf(int clock);
absl::StatusOr<int> Count();

// The first form of the wrapper that answered 1970 with no word: the failure
// of a StatusOr becomes a default.
timespec CoarseRealtimeByValueOr() {
  return ClockOf(CLOCK_REALTIME_COARSE).value_or(timespec{});  // HIT
}

// Another variable's failure is logged, not this one's; and the one of a call
// that is made twice is not the one that was logged.
timespec AnotherIsLogged() {
  absl::StatusOr<int> count = Count();
  absl::StatusOr<timespec> now = ClockOf(CLOCK_REALTIME_COARSE);
  bedrock::LogIfFailed(count, "the count is not known");
  return now.value_or(timespec{});  // HIT
}
timespec AnotherIsLoggedThisOneMoved() {
  absl::StatusOr<int> count = Count();
  absl::StatusOr<timespec> now = ClockOf(CLOCK_REALTIME_COARSE);
  bedrock::LogIfFailed(count, "the count is not known");
  return std::move(now).value_or(timespec{});  // HIT
}
// Logged in one branch only: the value_or is reached without it.
timespec LoggedInABranch(bool loud) {
  absl::StatusOr<timespec> now = ClockOf(CLOCK_REALTIME_COARSE);
  if (loud) {
    bedrock::LogIfFailed(now, "the clock reads zero");
  }
  return now.value_or(timespec{});  // HIT
}
timespec AskedTwice() {
  bedrock::LogIfFailed(ClockOf(CLOCK_REALTIME_COARSE), "the clock reads zero");
  return ClockOf(CLOCK_REALTIME_COARSE).value_or(timespec{});  // HIT
}

// The second form: the int of clock_gettime is a statement of its own.
timespec CoarseRealtimeBare() {
  timespec now = {};
  ::clock_gettime(CLOCK_REALTIME_COARSE, &now);  // HIT
  return now;
}

timespec CoarseRealtimeVoidCast() {
  timespec now = {};
  static_cast<void>(::clock_gettime(CLOCK_REALTIME_COARSE, &now));  // HIT
  return now;
}

void DroppedStatus() {
  Fetch().IgnoreError();       // HIT
  std::ignore = Fetch();       // HIT
  (void)Fetch();               // HIT
  static_cast<void>(Count());  // HIT
  (void)(Count());             // HIT
  Fetched().IgnoreError();     // HIT
}

void FunctionalCast() {
  return void(Fetch());  // HIT
}

// A call that is a statement of its own in a place that is not a block: under
// a case, a default or a label, and in a cast with parentheses.
void DroppedInOtherPlaces(int which, int fd) {
  switch (which) {
    case 1:
      ::close(fd);  // HIT
      break;
    default:
      ::close(fd);  // HIT
  }
done:
  ::close(fd);                  // HIT
  (void)(::close(fd));          // HIT
  if (which) ::close(fd);       // HIT
  while (which--) ::close(fd);  // HIT
  goto done;
}

void Annotations() {
  bedrock::LogIfFailed(Fetch(), "");  // HIT
  std::string_view why = "x";
  bedrock::LogIfFailed(Fetch(), why);  // HIT
}

void FunctionalCastOfCall(int fd) {
  return void(::close(fd));  // HIT
}

// A call whose argument makes a temporary sits under a cleanup of it, a call
// that is the body of a range-for under the loop.
void DroppedWithTemporaries(std::string_view name, int which) {
  ::unlink(std::string(name).c_str());             // HIT
  if (which) ::unlink(std::string(name).c_str());  // HIT
  switch (which) {
    case 1:
      ::unlink(std::string(name).c_str());  // HIT
      break;
    default:
      (void)::unlink(std::string(name).c_str());  // HIT
  }
  static_cast<void>(::unlink(std::string(name).c_str()));  // HIT
}

void DroppedInRangeFor(const int (&fds)[2]) {
  for (int fd : fds) ::close(fd);  // HIT
}

// A neighbour of those calls, whose result is a failure to handle.
void DroppedKill(int pid) {
  ::kill(pid, 0);  // HIT
}
