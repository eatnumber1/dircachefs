// Known-good input of failure_dropped.query: a failure that is returned,
// logged with what is lost, or decided on.
#include <sys/fsuid.h>
#include <time.h>
#include <unistd.h>

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {
void LogIfFailed(const absl::Status &, std::string_view);
template <typename T>
void LogIfFailed(const absl::StatusOr<T> &result, std::string_view what) {
  LogIfFailed(result.status(), what);
}
}  // namespace dcfs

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
    dcfs::LogIfFailed(now, "the coarse clock reads zero");
    return timespec{};
  }
  return *now;
}

void Logged() { dcfs::LogIfFailed(Fetch(), "the cache is not flushed"); }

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
