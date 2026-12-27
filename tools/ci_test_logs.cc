// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/ci_test_logs.h"

#include <fcntl.h>
#include <sys/stat.h>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "tools/directories.h"
#include "tools/text_files.h"

namespace dcfs {
namespace {

// Adds what `root` + `directory` holds: its regular files to `files` and its
// directories to `directories`, by their paths from `root`.
absl::Status ReadDirectory(const std::string &root,
                           const std::string &directory,
                           std::vector<std::string> &files,
                           std::vector<std::string> &directories) {
  ASSIGN_OR_RETURN(std::vector<std::string> names,
                   ListNames(absl::StrCat(root, directory)));
  for (const std::string &name : names) {
    std::string path = absl::StrCat(directory, "/", name);
    ASSIGN_OR_RETURN(struct stat info,
                     BackingFstatat(DirFd::kCwd, absl::StrCat(root, path),
                                    AT_SYMLINK_NOFOLLOW));
    if (S_ISDIR(info.st_mode)) directories.push_back(path);
    if (S_ISREG(info.st_mode)) files.push_back(path);
  }
  return absl::OkStatus();
}

// Adds to `files` the regular files under `root`, which may itself be a link,
// by their paths from it, each with a slash in front. The error is of the
// first directory it could not read; it reads the others all the same.
absl::Status FilesUnder(const std::string &root,
                        std::vector<std::string> &files) {
  absl::Status first = absl::OkStatus();
  std::vector<std::string> pending = {""};
  while (!pending.empty()) {
    std::string directory = std::move(pending.back());
    pending.pop_back();
    first.Update(ReadDirectory(root, directory, files, pending));
  }
  return first;
}

std::string_view NameOf(std::string_view path) {
  return path.substr(path.rfind('/') + 1);
}

bool IsKept(std::string_view path) {
  std::string_view name = NameOf(path);
  return name == "test.log" || name == "test.xml" || name == "outputs.zip" ||
         absl::StrContains(path, "/test.outputs/");
}

absl::Status Copy(const std::string &from, const std::string &to) {
  ASSIGN_OR_RETURN(std::string contents, ReadTextFile(from));
  RETURN_IF_ERROR(MakeDirectoryPath(to.substr(0, to.rfind('/'))));
  return WriteTextFile(to, contents, OldText::kReplaced);
}

}  // namespace

absl::Status CopyTestLogs(const std::string &testlogs, const std::string &out) {
  std::vector<std::string> files;
  absl::Status first = FilesUnder(testlogs, files);
  for (const std::string &file : files) {
    if (!IsKept(file)) continue;
    absl::Status copied =
        Copy(absl::StrCat(testlogs, file), absl::StrCat(out, file));
    if (copied.ok()) continue;
    first.Update(InternalErrorBuilder() << "copy " << file << ": " << copied);
  }
  return first;
}

std::string AcceleratorOf(const std::string &testlogs) {
  constexpr std::string_view kFellBack = "run-qemu.sh: using tcg";
  int total = 0;
  int emulated = 0;
  std::vector<std::string> files;
  absl::Status listed = FilesUnder(testlogs, files);
  for (const std::string &file : files) {
    if (NameOf(file) != "test.log") continue;
    ++total;
    absl::StatusOr<std::string> log =
        ReadTextFile(absl::StrCat(testlogs, file));
    listed.Update(log.status());
    if (log.ok() && absl::StrContains(*log, kFellBack)) ++emulated;
  }
  std::string unread =
      listed.ok() ? "" : absl::StrCat(" (not all read: ", listed, ")");
  if (total == 0) return absl::StrCat("accelerator: no test ran", unread);
  return absl::StrCat("accelerator: ", total - emulated, " of ", total,
                      " test logs show no TCG fallback (KVM), ", emulated,
                      " ran under TCG", unread);
}

}  // namespace dcfs
