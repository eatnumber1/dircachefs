// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Looks at a task that may end at any moment: a look that finds it ended says
// so, and does not fail.
#ifndef TEST_QEMU_GUEST_TASK_WATCH_H_
#define TEST_QEMU_GUEST_TASK_WATCH_H_

#include <sys/types.h>

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace dcfs {

// A pollable context-switch event on one task: perf_poll clears the pending
// wakeup on each poll, so polling this alongside a pidfd and pipe wakes on
// every switch without busy-spinning or timing out.
class SwitchWatch {
 public:
  // Of a task that has ended there is nothing to watch: not valid().
  static absl::StatusOr<SwitchWatch> Open(pid_t tid);
  SwitchWatch() = default;
  SwitchWatch(SwitchWatch &&other) noexcept
      : event_(std::move(other.event_)),
        buffer_(std::exchange(other.buffer_, nullptr)),
        size_(other.size_) {}
  SwitchWatch &operator=(SwitchWatch &&other) noexcept {
    if (this == &other) return *this;
    Reset();
    event_ = std::move(other.event_);
    buffer_ = std::exchange(other.buffer_, nullptr);
    size_ = other.size_;
    return *this;
  }
  SwitchWatch(const SwitchWatch &) = delete;
  SwitchWatch &operator=(const SwitchWatch &) = delete;
  ~SwitchWatch() { Reset(); }

  const FileDescriptor &fd() const { return event_; }
  bool valid() const { return event_.valid(); }

 private:
  SwitchWatch(FileDescriptor event, void *absl_nonnull buffer, size_t size)
      : event_(std::move(event)), buffer_(buffer), size_(size) {}

  void Reset();

  FileDescriptor event_;
  void *absl_nullable buffer_ = nullptr;
  size_t size_ = 0;
};

// Trimmed text of /proc/<pid>/<name>, or nullopt if the task went away.
absl::StatusOr<std::optional<std::string>> ReadProcField(pid_t pid,
                                                         std::string_view name);

// The direct child of `parent` in /proc, if one exists.
absl::StatusOr<std::optional<pid_t>> FindChildOf(pid_t parent);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_TASK_WATCH_H_
