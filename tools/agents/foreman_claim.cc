// SPDX-License-Identifier: MIT
#include "tools/agents/foreman_claim.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/types.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_flock.h"
#include "google/protobuf/json/json.h"
#include "tools/agents/foreman.pb.h"

namespace dcfs::foreman {
namespace {

// The lock file's mode: rw-r--r--, as the run's other files (chosen: the
// usual mode under umask 022).
constexpr mode_t kLockMode = 0644;

std::string LockPath(std::string_view lane) {
  return absl::StrCat(lane, "/", kLockFileName);
}

}  // namespace

absl::StatusOr<Claim> Claim::Acquire(std::string_view lane) {
  // No O_TRUNC: a refused claim leaves the holder's record as it is.
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(LockPath(lane), O_RDWR | O_CREAT, kLockMode));
  // LOCK_NB: flock(2) fails with EWOULDBLOCK, which is the refusal, instead
  // of waiting for the holder.
  RETURN_IF_ERROR(syscalls::flock(fd, LOCK_EX | LOCK_NB));
  return Claim(std::move(fd));
}

absl::StatusOr<Holder> Claim::ReadHolder(std::string_view lane) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(LockPath(lane), O_RDONLY));
  ASSIGN_OR_RETURN(std::string json, ReadAll(fd));
  Holder holder;
  if (json.empty()) {
    return holder;
  }
  RETURN_IF_ERROR(google::protobuf::json::JsonStringToMessage(json, &holder));
  return holder;
}

absl::Status Claim::Publish(const Holder &holder) {
  std::string json;
  RETURN_IF_ERROR(google::protobuf::json::MessageToJsonString(holder, &json));
  RETURN_IF_ERROR(backing::Ftruncate(fd_, 0));
  size_t written = 0;
  while (written < json.size()) {
    // pwrite(2) at the offset after what was written, because it returns the
    // count and may write fewer bytes than asked.
    ASSIGN_OR_RETURN(size_t count,
                     backing::Pwrite(fd_, json.data() + written,
                                     json.size() - written, written));
    if (count == 0) {
      return InternalErrorBuilder() << "the lock file write made no progress";
    }
    written += count;
  }
  return backing::Fsync(fd_);
}

}  // namespace dcfs::foreman
