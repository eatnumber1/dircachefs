// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/timestamps.h"

#include <fcntl.h>
#include <linux/stat.h>

#include <cstdint>
#include <ctime>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {

absl::Status AgeTheDirectory(std::string_view path) {
  constexpr time_t kOld = 1'000'000'000;
  struct timespec old[2] = {{.tv_sec = kOld, .tv_nsec = 0},
                            {.tv_sec = kOld, .tv_nsec = 0}};
  ASSIGN_OR_RETURN(FileDescriptor dir,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_DIRECTORY));
  return BackingFutimens(dir, old);
}

absl::Status WaitForTheClockPast(std::string_view dir,
                                 const struct timespec &time) {
  std::string scratch = absl::StrCat(dir, "/.clock_tick");
  std::pair<int64_t, int64_t> past(time.tv_sec, time.tv_nsec);
  while (true) {
    RETURN_IF_ERROR(WriteFile(scratch));
    ASSIGN_OR_RETURN(
        struct statx stamped,
        BackingStatx(DirFd::kCwd, scratch, AT_SYMLINK_NOFOLLOW, STATX_CTIME));
    if (std::pair<int64_t, int64_t>(stamped.stx_ctime.tv_sec,
                                    stamped.stx_ctime.tv_nsec) > past) {
      break;
    }
  }
  return BackingUnlinkat(DirFd::kCwd, scratch, 0);
}

}  // namespace dcfs
