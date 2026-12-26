// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "third_party/debian/image_inodes.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

// The inode that the answer to one `stat` describes; false if to none.
bool ParseInode(std::string_view answer, ImageInode &inode) {
  static const absl::NoDestructor<RE2> kAttributes(
      R"((?s)Inode: (\d+)\s+Type: (\w+)\s+Mode:\s+(\d+).*?)"
      R"(User:\s+(\d+)\s+Group:\s+(\d+)(?:\s+Project:\s+\d+)?\s+Size: (\d+))");
  static const absl::NoDestructor<RE2> kTimes(
      R"((?s)ctime: 0x([0-9a-f]+).*?mtime: 0x([0-9a-f]+))");
  static const absl::NoDestructor<RE2> kTarget(R"re(Fast link dest: "(.*)")re");
  if (!RE2::PartialMatch(answer, *kAttributes, &inode.number, &inode.type,
                         RE2::Octal(&inode.mode), &inode.uid, &inode.gid,
                         &inode.size) ||
      !RE2::PartialMatch(answer, *kTimes, RE2::Hex(&inode.ctime),
                         RE2::Hex(&inode.mtime))) {
    return false;
  }
  // Most inodes are no link and have none.
  static_cast<void>(RE2::PartialMatch(answer, *kTarget, &inode.target));
  return true;
}

}  // namespace

absl::StatusOr<absl::btree_map<std::string, ImageInode>> ImageInodes(
    std::string_view debugfs, std::string_view image,
    std::span<const std::string> paths) {
  std::string commands;
  for (const std::string &path : paths) {
    absl::StrAppend(&commands, "stat \"/", path, "\"\n");
  }
  std::vector<std::string> argv = {std::string(debugfs), "-f", "-",
                                   std::string(image)};
  ASSIGN_OR_RETURN(ProgramRun run, RunProgram(argv[0], argv, Capture::kStdout,
                                              {.input = commands}));
  // debugfs prints each command before its answer.
  std::vector<std::string_view> answers =
      absl::StrSplit(run.output, "debugfs: stat \"/");
  if (run.wait_status != 0 || answers.size() != paths.size() + 1) {
    return InternalErrorBuilder()
           << "debugfs: wait status " << run.wait_status << ", "
           << answers.size() - 1 << " answers to " << paths.size()
           << " questions";
  }
  absl::btree_map<std::string, ImageInode> inodes;
  for (size_t i = 0; i < paths.size(); ++i) {
    ImageInode inode;
    if (ParseInode(answers[i + 1], inode)) {
      inodes.emplace(paths[i], std::move(inode));
    }
  }
  return inodes;
}

}  // namespace dcfs
