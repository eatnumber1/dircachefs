// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/checking_observers.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/types/optional_ref.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/cost_counter.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/invariant_checker.h"
#include "dcfs/testonly/observers.h"

namespace dcfs::testonly {
namespace {

// Where the counters go: `file` if it is set, else a file of the daemon's own
// in `directory` if that is set, else nowhere (empty).
std::string CountersPath(std::string file, std::string_view directory,
                         pid_t pid, int64_t start_ticks) {
  if (!file.empty() || directory.empty()) return file;
  return CountersFileIn(directory, pid, start_ticks);
}

// The cost counter for the counters file `path` (empty: none). The file is
// replaced whole in its directory (cost_counter.h), which is held open for
// good like the console. One a test named ($DCFS_COUNTERS_FILE) it needs, so
// a failure to open its directory or to make the file aborts; one picked from
// the guest's directory is the cost report's, which a daemon in another root
// (nfs_test's chroot has no /tmp/cost-counters) has no way to reach, and that
// daemon runs without counters.
CostCounter *MakeCounter(const std::string &path, bool named) {
  if (path.empty()) return new CostCounter();
  std::string_view full(path);
  size_t slash = full.rfind('/');
  std::string_view dir =
      slash == std::string_view::npos ? "." : full.substr(0, slash + 1);
  std::string_view name =
      slash == std::string_view::npos ? full : full.substr(slash + 1);
  absl::StatusOr<FileDescriptor> opened =
      backing::Openat(DirFd::Cwd(), dir, O_RDONLY | O_DIRECTORY | O_NOCTTY);
  if (!opened.ok() && !named) {
    LOG(WARNING) << "no cost counters: " << opened.status();
    return new CostCounter();
  }
  CHECK_OK(opened) << "opening the counters file's directory " << dir;
  auto *dir_fd = new FileDescriptor(std::move(*opened));
  auto *counter =
      new CostCounter(absl::optional_ref<const FileDescriptor>(*dir_fd), name);
  // The file exists from the start, with zero counts, whatever an earlier
  // run left; a directory we cannot write, or a path ending in '/', stops
  // a daemon whose file a test named here.
  absl::Status published = counter->Publish();
  if (!published.ok() && !named) {
    LOG(WARNING) << "no cost counters: " << published;
    return new CostCounter();
  }
  CHECK_OK(published) << "writing the counters file " << path;
  return counter;
}

}  // namespace

Observers &CheckingObservers() {
  static Observers *observers = [] {
    // No console (outside a guest): the abort on stderr is all there is.
    absl::StatusOr<FileDescriptor> console =
        backing::Openat(DirFd::Cwd(), "/dev/console", O_WRONLY | O_NOCTTY);
    // The marker //test/qemu:invariant_checks_on_test looks for in the log
    // of a daemon in the fast tier's guest (the gate's self-check).
    LOG(WARNING) << "invariant checks: on (the testonly checking build; "
                    "docs/design.md, \"Runtime invariant checks\")";
    // The descriptors are never closed: the observers live for the life of
    // the process.
    auto *console_fd =
        console.ok() ? new FileDescriptor(std::move(*console)) : nullptr;
    auto *checker = new InvariantChecker(
        console_fd == nullptr
            ? std::nullopt
            : absl::optional_ref<const FileDescriptor>(*console_fd));
    // $DCFS_COUNTERS_FILE names the file; failing that, $DCFS_COUNTERS_DIR a
    // directory in which this daemon makes one of its own,
    // "daemon.<pid>.<start ticks>" (its start time from /proc/self/stat): a
    // guest that starts and kills daemons keeps the counts of each, and the
    // guest's cost report sums them.
    auto environment = [](const std::string &name) {
      const char *value = std::getenv(name.c_str());
      return std::string(value == nullptr ? "" : value);
    };
    std::string file = environment("DCFS_COUNTERS_FILE");
    // The process's own start time, which a pid that comes round again does
    // not share (0 if /proc has none: the name then repeats).
    absl::StatusOr<std::string> stat =
        testonly::ReadFileToString("/proc/self/stat");
    std::string path = CountersPath(
        file, environment("DCFS_COUNTERS_DIR"), syscalls::getpid(),
        (stat.ok() ? ProcessStartTicks(*stat) : std::nullopt).value_or(0));
    return new Observers({checker, MakeCounter(path, /*named=*/!file.empty())});
  }();
  return *observers;
}

}  // namespace dcfs::testonly
