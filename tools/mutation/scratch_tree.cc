// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/mutation/scratch_tree.h"

#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/ret_check.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "tools/directories.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/mutant_record.h"
#include "tools/mutation/program_host.h"

namespace dcfs {

absl::StatusOr<ScratchTree> ScratchTree::Create(const std::string &parent) {
  ASSIGN_OR_RETURN(std::string root, MakeTempDirectory(parent, "dcfs-mutate."));
  ScratchTree tree(std::move(root));
  RETURN_IF_ERROR(MakeDirectory(tree.source()));
  return tree;
}

absl::Status ScratchTree::CopyFrom(ProgramHost &host,
                                   const std::string &workspace) {
  ASSIGN_OR_RETURN(std::string files,
                   OutputOfProgram(host, {.argv = {"git", "ls-files", "-co",
                                                   "--exclude-standard", "-z"},
                                          .directory = workspace,
                                          .stdout_only = true}));
  std::string list = absl::StrCat(root_, "/files");
  std::string archive = absl::StrCat(root_, "/files.tar");
  RETURN_IF_ERROR(WriteStringToFile(list, files));
  // git also lists a file that the checkout has deleted.
  RETURN_IF_ERROR(
      OutputOfProgram(host, {.argv = {"tar", "--ignore-failed-read", "--null",
                                      "--no-recursion", "--files-from", list,
                                      "-cf", archive},
                             .directory = workspace})
          .status());
  RETURN_IF_ERROR(OutputOfProgram(host, {.argv = {"tar", "-xf", archive},
                                         .directory = source()})
                      .status());
  RETURN_IF_ERROR(syscalls::unlink(archive));
  absl::StatusOr<std::string> rc =
      ReadFileToString(absl::StrCat(workspace, "/user.bazelrc"));
  if (absl::IsNotFound(rc.status())) return absl::OkStatus();
  RETURN_IF_ERROR(rc.status());
  return WriteStringToFile(absl::StrCat(source(), "/user.bazelrc"), *rc);
}

absl::Status ScratchTree::Write(std::span<const PlannedMutant> mutants) {
  RET_CHECK(originals_.empty()) << "the last mutants are still written";
  absl::btree_map<std::string, std::vector<Mutant>> by_file;
  for (const PlannedMutant &planned : mutants) {
    by_file[planned.mutant.file].push_back(planned.mutant);
  }
  for (const auto &[file, mine] : by_file) {
    std::string path = absl::StrCat(source(), "/", file);
    ASSIGN_OR_RETURN(std::string original, ReadFileToString(path));
    ASSIGN_OR_RETURN(std::string mutated, WithMutants(original, mine));
    originals_.emplace(path, std::move(original));
    RETURN_IF_ERROR(WriteStringToFile(path, mutated));
  }
  return absl::OkStatus();
}

absl::Status ScratchTree::Restore() {
  for (const auto &[path, original] : originals_) {
    RETURN_IF_ERROR(WriteStringToFile(path, original));
  }
  originals_.clear();
  return absl::OkStatus();
}

absl::Status ScratchTree::Remove(ProgramHost &host) {
  RETURN_IF_ERROR(
      host.Run({.argv = {"chmod", "-R", "u+rwX", root_}, .directory = "/"})
          .status());
  return OutputOfProgram(host, {.argv = {"rm", "-rf", root_}, .directory = "/"})
      .status();
}

absl::StatusOr<absl::btree_set<std::string>> DiskCacheEntries(
    std::string_view directory) {
  absl::btree_set<std::string> entries;
  for (std::string_view kind : {"ac", "cas"}) {
    std::string top = absl::StrCat(directory, "/", kind);
    ASSIGN_OR_RETURN(std::vector<std::string> prefixes, ListNames(top));
    for (const std::string &prefix : prefixes) {
      std::string below = absl::StrCat(top, "/", prefix);
      ASSIGN_OR_RETURN(std::vector<std::string> names, ListNames(below));
      for (const std::string &name : names) {
        entries.insert(absl::StrCat(below, "/", name));
      }
    }
  }
  return entries;
}

absl::Status TrimDiskCacheTo(std::string_view directory,
                             const absl::btree_set<std::string> &keep) {
  ASSIGN_OR_RETURN(absl::btree_set<std::string> entries,
                   DiskCacheEntries(directory));
  for (const std::string &entry : entries) {
    if (keep.contains(entry)) continue;
    absl::Status removed = syscalls::unlink(entry);
    // Another program may have deleted it first.
    if (!removed.ok() && !absl::IsNotFound(removed)) return removed;
  }
  return absl::OkStatus();
}

}  // namespace dcfs
