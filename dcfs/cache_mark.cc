// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/cache_mark.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cerrno>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"

namespace dcfs {

CacheMark::CacheMark(FileDescriptor dir, std::string_view database)
    : dir_(std::move(dir)), name_(absl::StrCat(database, kSuffix)) {}

absl::StatusOr<bool> CacheMark::IsThere() {
  absl::Status found =
      BackingFstatat(dir_, name_, AT_SYMLINK_NOFOLLOW).status();
  is_missing_ = StatusToErrno(found) == ENOENT;
  if (is_missing_) return false;
  RETURN_IF_ERROR(found) << "looking for " << name_;
  return true;
}

absl::Status CacheMark::Make() {
  // The database's (main.cc).
  constexpr mode_t kMode = 0600;
  is_gone_ = false;
  RETURN_IF_ERROR(BackingOpenat(dir_, name_,
                                O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC,
                                kMode)
                      .status())
      << "making " << name_;
  RETURN_IF_ERROR(BackingFsync(dir_)) << "syncing the making of " << name_;
  is_missing_ = false;
  return absl::OkStatus();
}

absl::Status CacheMark::Remove() {
  if (is_gone_) return absl::OkStatus();
  is_missing_ = true;
  absl::Status removed = BackingUnlinkat(dir_, name_, 0);
  if (StatusToErrno(removed) != ENOENT) {
    RETURN_IF_ERROR(removed) << "removing " << name_;
  }
  RETURN_IF_ERROR(BackingFsync(dir_)) << "syncing the removal of " << name_;
  is_gone_ = true;
  return absl::OkStatus();
}

}  // namespace dcfs
