// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/checking_observers.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cstdlib>
#include <optional>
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
    FileDescriptor *counters_fd = nullptr;
    if (const char *path = std::getenv("DCFS_COUNTERS_FILE");
        path != nullptr && *path != '\0') {
      // chosen: 0644 (rw for the root daemon, r for others), a test record
      // that the guest's counter_value reads back
      // (test/qemu/guest/strace_lib.sh).
      constexpr mode_t kCountersMode = 0644;
      absl::StatusOr<FileDescriptor> opened = backing::Openat(
          DirFd::Cwd(), path, O_WRONLY | O_CREAT | O_TRUNC | O_NOCTTY,
          kCountersMode);
      CHECK_OK(opened) << "opening the counters file " << path;
      counters_fd = new FileDescriptor(std::move(*opened));
    }
    return new Observers(
        {checker,
         new CostCounter(
             counters_fd == nullptr
                 ? std::nullopt
                 : absl::optional_ref<const FileDescriptor>(*counters_fd))});
  }();
  return *observers;
}

}  // namespace dcfs::testonly
