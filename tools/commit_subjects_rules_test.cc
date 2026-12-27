// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every refusal of tools/commit_subjects.h cites a file of the tree. The
// refusals' texts are pinned through the command by commit_subjects_test.cc;
// this one makes each kind of them, with a runner that answers as git would,
// and checks the files (groundrules/refusal_testonly.h).
#include <span>
#include <string>
#include <utility>

#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"
#include "tools/commit_subjects.h"
#include "weakens/command_runner.h"

namespace dcfs {
namespace {

using ::testing::SizeIs;

// Answers `git interpret-trailers` with a fixed output and exit code.
class FixedRunner : public CommandRunner {
 public:
  FixedRunner(int exit_code, std::string output)
      : exit_code_(exit_code), output_(std::move(output)) {}

  absl::StatusOr<CommandResult> Run(
      std::span<const std::string> /*argv*/) override {
    return CommandResult{.exit_code = exit_code_, .output = output_};
  }

 private:
  int exit_code_;
  std::string output_;
};

TEST(CommitSubjectsRules, TheColumnRefusalsCiteFilesOfTheTree) {
  CommitMessage message{.hash = "abc1234",
                        .subject = std::string(kMaxCommitColumns + 1, 'x'),
                        .body = std::string(kMaxCommitColumns + 1, 'y')};
  EXPECT_THAT(TextsOfRealRules(CheckCommitColumns(message)), SizeIs(2));
}

TEST(CommitSubjectsRules, TheTrailerRefusalsCiteFilesOfTheTree) {
  CommitMessage message{.hash = "abc1234",
                        .subject = "26.13: short",
                        .body = "Weakens: a value\n"};
  // A key outside the final block, and a value that is no co-author.
  FixedRunner malformed(0, "Co-Authored-By: junk\n");
  EXPECT_THAT(TextsOfRealRules(CheckCommitTrailers(message, malformed)),
              SizeIs(2));
  // No co-author at all.
  FixedRunner none(0, "");
  EXPECT_THAT(TextsOfRealRules(CheckCommitTrailers(message, none)), SizeIs(2));
  FixedRunner failed(1, "");
  EXPECT_THAT(TextsOfRealRules(CheckCommitTrailers(message, failed)),
              SizeIs(1));
}

}  // namespace
}  // namespace dcfs
