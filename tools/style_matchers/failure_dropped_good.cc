// Known-good input of failure_dropped.query: a failure that is returned,
// logged with what is lost, or decided on.
#include <sys/fsuid.h>
#include <time.h>
#include <unistd.h>

#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace bedrock {
void LogIfFailed(const absl::Status &, std::string_view);
template <typename T>
void LogIfFailed(const absl::StatusOr<T> &result, std::string_view what) {
  LogIfFailed(result.status(), what);
}
}  // namespace bedrock

absl::Status Fetch();
absl::StatusOr<timespec> ClockOf(int clock);

absl::StatusOr<timespec> Returned() {
  timespec now = {};
  if (::clock_gettime(CLOCK_REALTIME_COARSE, &now) != 0) {
    return absl::InternalError("clock_gettime");
  }
  return now;
}

timespec Decided() {
  absl::StatusOr<timespec> now = ClockOf(CLOCK_REALTIME_COARSE);
  if (!now.ok()) {
    bedrock::LogIfFailed(now, "the coarse clock reads zero");
    return timespec{};
  }
  return *now;
}

void Logged() { bedrock::LogIfFailed(Fetch(), "the cache is not flushed"); }

// Logged, then the default: one path, with no branch of its own.
timespec LoggedThenDefault() {
  absl::StatusOr<timespec> now = ClockOf(CLOCK_REALTIME_COARSE);
  bedrock::LogIfFailed(now, "the coarse clock reads zero");
  return now.value_or(timespec{});
}

// The value is moved out: the variable is the same one.
timespec LoggedThenMoved() {
  absl::StatusOr<timespec> now = ClockOf(CLOCK_REALTIME_COARSE);
  bedrock::LogIfFailed(now, "the coarse clock reads zero");
  return std::move(now).value_or(timespec{});
}

// The log stands in a block around the one of the default.
timespec LoggedInTheBlockAround(bool early) {
  absl::StatusOr<timespec> now = ClockOf(CLOCK_REALTIME_COARSE);
  bedrock::LogIfFailed(now, "the coarse clock reads zero");
  if (early) {
    return now.value_or(timespec{});
  }
  return timespec{};
}

// The same where one failure is expected, and none to log.
absl::Status OkIfExpected(absl::Status status);
timespec LoggedUnlessExpected() {
  absl::StatusOr<timespec> now = ClockOf(CLOCK_REALTIME_COARSE);
  bedrock::LogIfFailed(OkIfExpected(now.status()),
                       "the coarse clock reads zero");
  return now.value_or(timespec{});
}

// A libc function that is not in the list, or whose result is void, is not
// this check's.
void Others() { ::tzset(); }

// A result that is compared is decided on, with temporaries in the arguments
// or in the body of a range-for.
bool Compared(std::string_view name, const int (&fds)[2]) {
  bool all = ::unlink(std::string(name).c_str()) == 0;
  for (int fd : fds) all = all && ::close(fd) == 0;
  return all;
}

// A call whose result is no failure to handle: these return only when they
// failed (errno says which) or return the previous id.
void NoFailureToHandle(char *const argv[]) {
  ::execv("/bin/true", argv);
  ::execve("/bin/true", argv, argv);
  ::pause();
  ::setfsuid(0);
  ::setfsgid(0);
}
