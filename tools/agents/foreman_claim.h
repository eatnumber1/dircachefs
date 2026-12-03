// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_AGENTS_FOREMAN_CLAIM_H_
#define DCFS_TOOLS_AGENTS_FOREMAN_CLAIM_H_

// The lane claim: formal/foreman.tla's Admit takes the lane atomically or
// Refuse leaves it as it was. A claim is a flock(2) on <lane>/.foreman.lock,
// held by the open file description: whoever holds a descriptor of it (the
// launcher, then the run owner it forks) holds the claim, and the kernel
// drops it when the last one closes, even if that process is killed.

#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/fd.h"
#include "tools/agents/foreman.pb.h"

namespace dcfs::foreman {

// The lock file's name in the lane.
inline constexpr std::string_view kLockFileName = ".foreman.lock";

class Claim {
 public:
  // Takes the lane's claim without waiting. The error is kUnavailable when
  // another run holds it (flock(2) says EWOULDBLOCK); the lock file is
  // created if it is not there, and left as it is on that error. On success
  // the previous holder's record is erased, so ReadHolder finds none until
  // Publish.
  static absl::StatusOr<Claim> Acquire(std::string_view lane);

  // Who holds the lane's claim: what the holder published, or an empty
  // Holder when it has not published yet.
  static absl::StatusOr<Holder> ReadHolder(std::string_view lane);

  // Records the holder in the lock file, for the launches that are refused.
  absl::Status Publish(const Holder &holder);

 private:
  explicit Claim(FileDescriptor fd) : fd_(std::move(fd)) {}

  FileDescriptor fd_;
};

}  // namespace dcfs::foreman

#endif  // DCFS_TOOLS_AGENTS_FOREMAN_CLAIM_H_
