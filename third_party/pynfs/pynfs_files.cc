// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The runner's file readers (pynfs_files.h).
#include "third_party/pynfs/pynfs_files.h"

#include <fcntl.h>

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "third_party/pynfs/pynfs_tests.h"

namespace dcfs {
namespace {

// The whole file at `path`: a read error is an error, never a shorter text.
absl::StatusOr<std::string> ReadWholeFile(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  ASSIGN_OR_RETURN(std::string text, ReadAll(fd), _ << "reading " << path);
  return text;
}

}  // namespace

absl::StatusOr<std::vector<std::string>> ReadPynfsTestList(
    std::string_view path) {
  ASSIGN_OR_RETURN(std::string text, ReadWholeFile(path));
  ASSIGN_OR_RETURN(std::vector<std::string> codes, ParsePynfsTestList(text),
                   _ << "in " << path);
  return codes;
}

absl::StatusOr<std::vector<PynfsBaselineEntry>> ReadPynfsBaseline(
    std::string_view path) {
  ASSIGN_OR_RETURN(std::string text, ReadWholeFile(path));
  ASSIGN_OR_RETURN(std::vector<PynfsBaselineEntry> entries,
                   ParsePynfsBaseline(text), _ << "in " << path);
  return entries;
}

absl::StatusOr<std::vector<std::string>> SelectPynfsRequest(
    const std::vector<std::string> &explicit_request,
    const std::vector<std::string> &cmdline_codes, std::string_view list_path) {
  if (std::optional<std::vector<std::string>> request =
          PynfsRequestOverride(explicit_request, cmdline_codes);
      request.has_value()) {
    return *std::move(request);
  }
  return ReadPynfsTestList(list_path);
}

}  // namespace dcfs
