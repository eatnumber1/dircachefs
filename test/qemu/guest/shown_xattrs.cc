// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/shown_xattrs.h"

#include <fcntl.h>
#include <sys/stat.h>  // IWYU pragma: keep (struct stat)

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"

namespace dcfs {
namespace {
constexpr size_t kRoom = 4096;  // chosen: more than a test's names or value
}  // namespace

absl::StatusOr<std::vector<uint8_t>> XattrOf(std::string_view path,
                                             std::string_view name) {
  std::vector<uint8_t> value(kRoom);
  ASSIGN_OR_RETURN(size_t length,
                   BackingGetxattr(path, name, value.data(), value.size()));
  value.resize(length);
  return value;
}

absl::StatusOr<std::vector<std::string>> XattrNamesOf(std::string_view path) {
  std::array<char, kRoom> list{};
  ASSIGN_OR_RETURN(size_t length,
                   BackingListxattr(path, list.data(), list.size()));
  std::vector<std::string> names = absl::StrSplit(
      std::string_view(list.data(), length), '\0', absl::SkipEmpty());
  std::ranges::sort(names);
  return names;
}

absl::StatusOr<std::string> ShownXattrs(std::string_view path) {
  ASSIGN_OR_RETURN(struct stat st, BackingFstatat(DirFd::kCwd, path, 0));
  std::string shown =
      absl::StrFormat("mode %o, of %d:%d\n", st.st_mode, st.st_uid, st.st_gid);
  ASSIGN_OR_RETURN(std::vector<std::string> names, XattrNamesOf(path));
  for (const std::string &name : names) {
    absl::StatusOr<std::vector<uint8_t>> value = XattrOf(path, name);
    absl::StrAppend(
        &shown, name, "=",
        value.ok()
            ? absl::BytesToHexString(std::string_view(
                  reinterpret_cast<const char *>(value->data()), value->size()))
            : ErrnoToErrorName(StatusToErrno(value.status())),
        "\n");
  }
  return shown;
}

}  // namespace dcfs
