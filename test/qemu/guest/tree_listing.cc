// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/tree_listing.h"

#include <fcntl.h>
#include <sys/stat.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"

namespace dcfs {
namespace {

// `path`, a symlink's own and not its target's.
absl::StatusOr<std::string> Entry(const std::string &path) {
  ASSIGN_OR_RETURN(struct stat st,
                   BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
  std::string target;
  if (S_ISLNK(st.st_mode)) {
    ASSIGN_OR_RETURN(target, syscalls::readlink(path));
  }
  return absl::StrFormat("%d %o links=%d %d:%d size=%d -> '%s'", st.st_ino,
                         st.st_mode, st.st_nlink, st.st_uid, st.st_gid,
                         st.st_size, target);
}

}  // namespace

absl::StatusOr<std::vector<std::string>> Listing(std::string_view root) {
  ASSIGN_OR_RETURN(std::string own, Entry(std::string(root)));
  std::vector<std::string> listing = {own};
  ASSIGN_OR_RETURN(std::vector<std::string> paths, ListTree(root));
  for (const std::string &path : paths) {
    ASSIGN_OR_RETURN(std::string entry, Entry(path));
    listing.push_back(absl::StrCat(path.substr(root.size()), " ", entry));
  }
  return listing;
}

}  // namespace dcfs
