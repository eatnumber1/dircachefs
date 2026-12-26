// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/host_tools_link.h"

#include <sys/stat.h>
#include <sys/types.h>

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"

namespace dcfs {
namespace {

constexpr mode_t kParentMode = 0700;
constexpr mode_t kUnsafeMode = 022;  // Group and other may write.
constexpr uint64_t kFnvOffset = 14695981039346656037ULL;
constexpr uint64_t kFnvPrime = 1099511628211ULL;

// A name for `directory` that is as short as any other and the same on every
// run (FNV-1a, 64 bits): absl's hash is seeded per process.
std::string ShortName(std::string_view directory) {
  uint64_t hash = kFnvOffset;
  for (char c : directory) {
    hash = (hash ^ static_cast<unsigned char>(c)) * kFnvPrime;
  }
  return absl::StrFormat("%016x", hash);
}

}  // namespace

absl::StatusOr<std::string> HostToolsLink(const std::string &parent,
                                          const std::string &directory) {
  // An existing parent is the answer too; the checks below judge what is there.
  (void)syscalls::mkdir(parent, kParentMode);
  absl::StatusOr<struct stat> made = syscalls::stat(parent);
  if (!made.ok()) return made.status();
  // stat follows a symlink, which readlink alone says is one.
  if (syscalls::readlink(parent).ok() || !S_ISDIR(made->st_mode) ||
      made->st_uid != syscalls::geteuid() ||
      (made->st_mode & kUnsafeMode) != 0) {
    return FailedPreconditionErrorBuilder()
           << parent << " is not a directory of this user's alone; fix: remove "
           << parent << " (another user or a stale run made it)";
  }
  std::string link = absl::StrCat(parent, "/", ShortName(directory));
  // The name is the directory's hash, so what the link says is a function of
  // its name: symlink(2) makes it whole or not at all, and a run that loses
  // the race to another run of the same directory finds the same target. A
  // link that says another directory is a hash collision, refused.
  absl::Status made_link = syscalls::symlink(directory, link);
  absl::StatusOr<std::string> current = syscalls::readlink(link);
  if (!current.ok()) return made_link.ok() ? current.status() : made_link;
  if (*current != directory) {
    return FailedPreconditionErrorBuilder()
           << link << " names " << *current << ", not " << directory
           << "; fix: remove " << link;
  }
  return link;
}

}  // namespace dcfs
