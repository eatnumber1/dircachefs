// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/drop_llvm_archive.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"

namespace dcfs {
namespace {

// The hexadecimal digits of a sha256.
constexpr std::size_t kHashDigits = 64;

bool IsHash(std::string_view text) {
  return text.size() == kHashDigits && absl::c_all_of(text, [](char c) {
           return absl::ascii_isxdigit(static_cast<unsigned char>(c));
         });
}

}  // namespace

absl::StatusOr<std::string> LlvmArchiveHash(std::string_view module) {
  std::vector<std::string_view> hashes;
  bool inside = false;
  for (std::string_view line : absl::StrSplit(module, '\n')) {
    if (line == "    name = \"dcfs_llvm\",") inside = true;
    if (line == ")") inside = false;
    // Four spaces: an argument of the call, not one of a pin inside it.
    if (inside && absl::ConsumePrefix(&line, "    sha256 = \"") &&
        absl::ConsumeSuffix(&line, "\",")) {
      hashes.push_back(line);
    }
  }
  if (hashes.size() == 1 && IsHash(hashes.front())) {
    return std::string(hashes.front());
  }
  return InvalidArgumentErrorBuilder()
         << "MODULE.bazel's dcfs_llvm has no one sha256";
}

absl::Status DropLlvmArchive(std::string_view module, std::string_view cache) {
  ASSIGN_OR_RETURN(std::string hash, LlvmArchiveHash(module));
  absl::Status removed = syscalls::unlink(
      absl::StrCat(cache, "/content_addressable/sha256/", hash, "/file"));
  return absl::IsNotFound(removed) ? absl::OkStatus() : removed;
}

}  // namespace dcfs
