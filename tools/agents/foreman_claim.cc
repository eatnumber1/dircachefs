// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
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
  // No O_TRUNC: a refused claim leaves the holder's record as it is; the
  // holder truncates after the flock.
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(LockPath(lane), O_RDWR | O_CREAT, kLockMode));
  // LOCK_NB: flock(2) fails with EWOULDBLOCK, which is the refusal, instead
  // of waiting for the holder.
  RETURN_IF_ERROR(syscalls::flock(fd, LOCK_EX | LOCK_NB));
  // Only the holder of the lock gets here (flock(2): "Only one process may
  // hold an exclusive lock" on a file), and the lock file still has the last
  // holder's record, of a run that has ended. Until this holder publishes
  // (after preflight and apply), a refused launch reads the file, so empty
  // it: ReadHolder then says "no record yet", not a finished run's id.
  // ftruncate(2) changes the size only ("The file offset is not changed"),
  // and Publish writes at explicit offsets. A refused reader that opened the
  // file between the flock above and this call still reads the old record;
  // that window is the two calls, and no order closes it: truncating before
  // the flock would erase a live holder's record.
  RETURN_IF_ERROR(backing::Ftruncate(fd, 0));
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
