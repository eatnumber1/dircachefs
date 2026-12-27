// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/installed_guard.h"

#include <sys/types.h>

#include <cerrno>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "tools/agents/agent_checkout.h"
#include "tools/mutation/sha256.h"

namespace dcfs {
namespace {

constexpr std::string_view kSeparator = "  ";

// Puts `text` at `path` in one step: a hook may run the file at any time.
absl::Status ReplaceFile(const std::string &path, std::string_view text,
                         mode_t mode) {
  std::string scratch = absl::StrCat(path, ".new");
  RETURN_IF_ERROR(WriteStringToFile(scratch, text));
  RETURN_IF_ERROR(syscalls::chmod(scratch, mode));
  return syscalls::rename(scratch, path);
}

}  // namespace

absl::StatusOr<std::string> ManifestOf(std::string_view root,
                                       std::span<const std::string> paths) {
  std::string manifest;
  for (const std::string &path : paths) {
    ASSIGN_OR_RETURN(std::string text,
                     ReadFileToString(absl::StrCat(root, "/", path)));
    absl::StrAppend(&manifest, Sha256Hex(text), kSeparator, path, "\n");
  }
  return manifest;
}

absl::Status CheckManifest(std::string_view root, std::string_view manifest) {
  if (manifest.empty()) {
    return FailedPreconditionErrorBuilder() << "its manifest is empty";
  }
  for (std::string_view line :
       absl::StrSplit(manifest, '\n', absl::SkipEmpty())) {
    std::vector<std::string> digest_and_path =
        absl::StrSplit(line, absl::MaxSplits(kSeparator, 1));
    absl::StatusOr<std::string> now =
        ManifestOf(root, std::span(digest_and_path).subspan(1));
    if (!now.ok() || *now != absl::StrCat(line, "\n")) {
      return FailedPreconditionErrorBuilder()
             << digest_and_path.back() << " has changed since it was built";
    }
  }
  return absl::OkStatus();
}

absl::Status InstallGuard(std::string_view main, std::string_view program,
                          std::string_view manifest) {
  RETURN_IF_ERROR(CheckManifest(main, manifest));
  std::string directory = absl::StrCat(main, "/", kGuardDirectory);
  LogIfFailed(OkIfErrno(MakeDirectory(directory), EEXIST), "the guard");
  // A guard that runs between the two says that it is out of date.
  constexpr mode_t kProgram = 0755;
  constexpr mode_t kText = 0644;
  RETURN_IF_ERROR(
      ReplaceFile(absl::StrCat(directory, "/", kGuardName), program, kProgram));
  return ReplaceFile(absl::StrCat(directory, "/", kManifestName), manifest,
                     kText);
}

absl::Status CheckIsCurrent(std::string_view program) {
  std::string directory = PathFrom(program, "..");
  ASSIGN_OR_RETURN(std::string manifest, ReadFileToString(absl::StrCat(
                                             directory, "/", kManifestName)));
  return CheckManifest(PathFrom(directory, ".."), manifest);
}

}  // namespace dcfs
