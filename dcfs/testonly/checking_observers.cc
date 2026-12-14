// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/checking_observers.h"

#include <fcntl.h>

#include <cstddef>
#include <cstdlib>
#include <optional>
#include <string_view>
#include <utility>

#include "absl/log/check.h"
#include "absl/log/log.h"
#include "absl/status/statusor.h"
#include "absl/types/optional_ref.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/testonly/cost_counter.h"
#include "dcfs/testonly/invariant_checker.h"
#include "dcfs/testonly/observers.h"

namespace dcfs::testonly {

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
    const char *path = std::getenv("DCFS_COUNTERS_FILE");
    if (path == nullptr || *path == '\0') {
      return new Observers({checker, new CostCounter()});
    }
    // The counters file is replaced whole in its directory
    // (cost_counter.h), which is held open for good like the console.
    std::string_view full(path);
    size_t slash = full.rfind('/');
    std::string_view dir =
        slash == std::string_view::npos ? "." : full.substr(0, slash + 1);
    std::string_view name =
        slash == std::string_view::npos ? full : full.substr(slash + 1);
    absl::StatusOr<FileDescriptor> opened =
        backing::Openat(DirFd::Cwd(), dir, O_RDONLY | O_DIRECTORY | O_NOCTTY);
    CHECK_OK(opened) << "opening the counters file's directory " << dir;
    auto *dir_fd = new FileDescriptor(std::move(*opened));
    auto *counter = new CostCounter(
        absl::optional_ref<const FileDescriptor>(*dir_fd), name);
    // The file exists from the start, with zero counts, whatever an earlier
    // run left; a directory we cannot write, or a path ending in '/', stops
    // the daemon here.
    CHECK_OK(counter->Publish()) << "writing the counters file " << path;
    return new Observers({checker, counter});
  }();
  return *observers;
}

}  // namespace dcfs::testonly
