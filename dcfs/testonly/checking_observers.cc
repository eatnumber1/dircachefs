// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/checking_observers.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/log/log.h"
#include "absl/status/statusor.h"
#include "absl/types/optional_ref.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_environment.h"
#include "bedrock/testonly/files.h"
#include "dcfs/testonly/cost_counter.h"
#include "dcfs/testonly/invariant_checker.h"
#include "dcfs/testonly/observers.h"

namespace dcfs {
namespace {

// Where the counters go: `file` if it is set, else a file of the daemon's own
// in `directory` if that is set, else nowhere (empty).
std::string CountersPath(std::string file, std::string_view directory,
                         pid_t pid, int64_t start_ticks) {
  if (!file.empty() || directory.empty()) return file;
  return CountersFileIn(directory, pid, start_ticks);
}

}  // namespace

Observers &CheckingObservers() {
  static Observers *observers = [] {
    // No console (outside a guest): the abort on stderr is all there is.
    absl::StatusOr<FileDescriptor> console =
        BackingOpenat(DirFd::kCwd, "/dev/console", O_WRONLY | O_NOCTTY);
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
    auto environment = [](std::string_view name) -> std::string {
      std::optional<std::string> value = syscalls::getenv(name);
      if (!value.has_value()) return "";
      return *std::move(value);
    };
    std::string file = environment("DCFS_COUNTERS_FILE");
    // The process's own start time, which a pid that comes round again does
    // not share (0 if /proc has none: the name then repeats).
    absl::StatusOr<std::string> stat = ReadFileToString("/proc/self/stat");
    std::string path = CountersPath(
        file,
        CountersDirectory(environment("DCFS_COUNTERS_DIR"), "/proc/1/root"),
        syscalls::getpid(),
        (stat.ok() ? ProcessStartTicks(*stat) : std::nullopt).value_or(0));
    return new Observers(
        {checker, MakeCostCounter(path, /*named=*/!file.empty()).release()});
  }();
  return *observers;
}

}  // namespace dcfs
