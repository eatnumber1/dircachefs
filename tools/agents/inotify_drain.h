// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_AGENTS_INOTIFY_DRAIN_H_
#define DCFS_TOOLS_AGENTS_INOTIFY_DRAIN_H_

#include <linux/limits.h>  // NAME_MAX
#include <sys/inotify.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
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
// readable. Returns the union of the masks of the events read (the events of
// inotify(7) pack back to back, each sizeof(struct inotify_event) + `len`
// bytes), for a waiter that looks at what happened to its watch.
inline absl::StatusOr<uint32_t> DrainInotifyMasks(
    const FileDescriptor &inotify) {
  std::array<char, kInotifyBuffer> events{};
  ASSIGN_OR_RETURN(size_t read,
                   backing::Read(inotify, events.data(), events.size()));
  uint32_t seen = 0;
  for (size_t pos = 0; pos + sizeof(struct inotify_event) <= read;) {
    struct inotify_event event{};
    std::memcpy(&event, events.data() + pos, sizeof(event));
    seen |= event.mask;
    pos += sizeof(event) + event.len;
  }
  return seen;
}

// DrainInotifyMasks for a waiter that looks at its file again whatever the
// events were.
inline absl::Status DrainInotify(const FileDescriptor &inotify) {
  return DrainInotifyMasks(inotify).status();
}

}  // namespace dcfs::agents

#endif  // DCFS_TOOLS_AGENTS_INOTIFY_DRAIN_H_
