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
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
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

absl::StatusOr<std::string> LlvmArchiveHash(std::string_view files) {
  std::vector<std::string_view> hashes;
  for (std::string_view line : absl::StrSplit(files, '\n')) {
    std::vector<std::string_view> words = absl::StrSplit(line, ' ');
    if (words.size() == 2 && absl::StartsWith(words.front(), "LLVM-")) {
      hashes.push_back(words.back());
    }
  }
  if (hashes.size() == 1 && IsHash(hashes.front())) {
    return std::string(hashes.front());
  }
  return InvalidArgumentErrorBuilder()
         << "toolchain_files.txt has no one sha256 of LLVM's archive";
}

absl::Status DropLlvmArchive(std::string_view files, std::string_view cache) {
  ASSIGN_OR_RETURN(std::string hash, LlvmArchiveHash(files));
  absl::Status removed = syscalls::unlink(
      absl::StrCat(cache, "/content_addressable/sha256/", hash, "/file"));
  return absl::IsNotFound(removed) ? absl::OkStatus() : removed;
}

}  // namespace dcfs
