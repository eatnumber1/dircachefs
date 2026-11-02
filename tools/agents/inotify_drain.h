// SPDX-License-Identifier: MIT
#ifndef DCFS_TOOLS_AGENTS_INOTIFY_DRAIN_H_
#define DCFS_TOOLS_AGENTS_INOTIFY_DRAIN_H_

#include <linux/limits.h>  // NAME_MAX
#include <sys/inotify.h>

#include <array>
#include <cstddef>

#include "absl/status/status.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"

namespace dcfs::agents {

// Room for one inotify event: inotify(7) gives
// sizeof(struct inotify_event) + NAME_MAX + 1 as the buffer that always holds
// one event.
inline constexpr size_t kInotifyBuffer =
    sizeof(struct inotify_event) + NAME_MAX + 1;

// Reads the pending events of `inotify` away, after poll(2) reported it
// readable: the read does not block; inotify(7) lists EINVAL for a buffer too
// small for one event, which kInotifyBuffer is not, so a failure here is not
// expected and ends the wait rather than spinning on a descriptor that stays
// readable. The events themselves are not looked at: every waiter that calls
// it looks at its file again.
inline absl::Status DrainInotify(const FileDescriptor &inotify) {
  std::array<char, kInotifyBuffer> events{};
  return backing::Read(inotify, events.data(), events.size()).status();
}

}  // namespace dcfs::agents

#endif  // DCFS_TOOLS_AGENTS_INOTIFY_DRAIN_H_
