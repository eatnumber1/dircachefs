// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/rule_tree.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "tools/directories.h"
#include "tools/rules_gen.h"

namespace dcfs {
absl::StatusOr<std::string> ReadTextFile(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  return ReadAll(fd);
}

absl::Status WriteTextFile(std::string_view path, std::string_view text) {
  constexpr mode_t kMode = 0666;  // before the umask
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(path, O_WRONLY | O_CREAT | O_TRUNC, kMode));
  while (!text.empty()) {
    ASSIGN_OR_RETURN(size_t written,
                     BackingWrite(fd, text.data(), text.size()));
    text.remove_prefix(written);
  }
  return absl::OkStatus();
}

absl::StatusOr<FileTexts> ReadRuleTree(std::string_view root) {
  FileTexts files;
  std::vector<std::string> directories = {"docs/rules"};
  while (!directories.empty()) {
    std::string directory = std::move(directories.back());
    directories.pop_back();
    ASSIGN_OR_RETURN(std::vector<std::string> names,
                     ListNames(absl::StrCat(root, "/", directory)));
    for (const std::string &name : names) {
      std::string path = absl::StrCat(directory, "/", name);
      std::string full_path = absl::StrCat(root, "/", path);
      ASSIGN_OR_RETURN(struct stat found, syscalls::stat(full_path));
      if (S_ISDIR(found.st_mode)) {
        directories.push_back(path);
      } else if (name.ends_with(".md")) {
        ASSIGN_OR_RETURN(files[path], ReadTextFile(full_path));
      }
    }
  }
  for (const std::string &path : GuidePagePaths()) {
    absl::StatusOr<std::string> text =
        ReadTextFile(absl::StrCat(root, "/", path));
    if (absl::IsNotFound(text.status())) continue;
    RETURN_IF_ERROR(text.status());
    files[path] = *text;
  }
  return files;
}

absl::Status AddSharedRules(const std::vector<std::string> &paths,
                            FileTexts &files) {
  for (const std::string &path : paths) {
    ASSIGN_OR_RETURN(files[SharedRulePath(path)], ReadTextFile(path));
  }
  return absl::OkStatus();
}

absl::Status WriteStaleRulePages(std::string_view root,
                                 const FileTexts &files) {
  FileTexts pages = RulePages(files);
  for (const StalePage &page : StaleRulePages(files)) {
    std::string path = absl::StrCat(root, "/", page.path);
    if (page.orphan) {
      RETURN_IF_ERROR(syscalls::unlink(path));
      continue;
    }
    RETURN_IF_ERROR(
        MakeDirectoryPath(std::string_view(path).substr(0, path.rfind('/'))));
    RETURN_IF_ERROR(WriteTextFile(path, pages[page.path]));
  }
  return absl::OkStatus();
}

}  // namespace dcfs
