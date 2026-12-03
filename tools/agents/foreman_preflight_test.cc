// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Preflight of a lane over real git repositories: the checkout bug and the
// dirty-tree bug of formal/README-foreman.md, and "nothing is written before
// the decision".
#include "tools/agents/foreman_preflight.h"

#include <fcntl.h>
#include <sys/stat.h>

#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/strip.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/process_runner.h"

namespace dcfs::foreman {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

// The directories git is found in (the test's own PATH is not the host's).
constexpr char kPath[] = "/usr/bin:/bin";

class PreflightTest : public ::testing::Test {
 protected:
  PreflightTest() : runner_(kPath) {}

  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(lane_, syscalls::mkdtemp("/tmp/preflight.XXXXXX"));
    Git({"init", "-q", "-b", "main"});
    Git({"config", "user.email", "t@example.com"});
    Git({"config", "user.name", "t"});
    Write("a.txt", "a\n");
    Git({"add", "a.txt"});
    Git({"commit", "-q", "-m", "base"});
  }
  void TearDown() override { testonly::RemoveAll(lane_); }

  // Runs `git -C lane args`, and the test fails if git does.
  std::string Git(const std::vector<std::string> &args) {
    std::vector<std::string> argv = {"git", "-C", lane_};
    argv.insert(argv.end(), args.begin(), args.end());
    absl::StatusOr<test_first::CommandResult> result = runner_.Run(argv);
    EXPECT_THAT(result, IsOk());
    if (!result.ok()) return "";
    EXPECT_EQ(result->exit_code, 0)
        << absl::StrJoin(args, " ") << ": " << result->output;
    return std::string(absl::StripTrailingAsciiWhitespace(result->output));
  }

  void Write(const std::string &name, const std::string &text) {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fd,
        syscalls::open(lane_ + "/" + name, O_WRONLY | O_CREAT | O_TRUNC, 0644));
    ASSERT_THAT(backing::Write(fd, text.data(), text.size()).status(), IsOk());
  }

  // Everything a preflight must not touch: every path of the lane with its
  // size and modification time, and the refs.
  std::string Snapshot() {
    std::string out = Git({"for-each-ref"}) + Git({"rev-parse", "HEAD"});
    absl::StatusOr<std::vector<std::string>> tree = testonly::ListTree(lane_);
    EXPECT_THAT(tree, IsOk());
    for (const std::string &path : *tree) {
      absl::StatusOr<struct stat> st = syscalls::stat(path);
      if (!st.ok()) continue;
      absl::StrAppend(&out, "\n", path, " ", st->st_size, " ",
                      st->st_mtim.tv_sec, ".", st->st_mtim.tv_nsec);
    }
    return out;
  }

  // The branch `topic` with one commit the base lacks, with main checked out
  // again and advanced by a commit of its own.
  void MakeDivergedTopic() {
    Git({"switch", "-q", "-c", "topic"});
    Write("topic.txt", "t\n");
    Git({"add", "topic.txt"});
    Git({"commit", "-q", "-m", "topic work"});
    Git({"switch", "-q", "main"});
    Write("b.txt", "b\n");
    Git({"add", "b.txt"});
    Git({"commit", "-q", "-m", "main moved"});
  }

  test_first::ProcessRunner runner_;
  std::string lane_;
};

TEST_F(PreflightTest, ADirtyTreeIsRefusedAndNothingIsWritten) {
  Write("a.txt", "changed\n");
  const std::string before = Snapshot();
  EXPECT_THAT(Decide(runner_, lane_, "topic", "main", Existing::kContinue),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("uncommitted")));
  EXPECT_EQ(Snapshot(), before);
}

TEST_F(PreflightTest, AStagedChangeIsDirtyToo) {
  Write("a.txt", "changed\n");
  Git({"add", "a.txt"});
  EXPECT_THAT(Decide(runner_, lane_, "topic", "main", Existing::kContinue),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

TEST_F(PreflightTest, AnUntrackedFileIsNotDirty) {
  // git carries no untracked file across a checkout.
  Write("scratch.txt", "x\n");
  EXPECT_THAT(Decide(runner_, lane_, "topic", "main", Existing::kContinue),
              IsOk());
}

TEST_F(PreflightTest, ANewBranchIsPlannedFromTheBaseAndNothingIsWritten) {
  const std::string before = Snapshot();
  ASSERT_OK_AND_ASSIGN(PreflightPlan plan, Decide(runner_, lane_, "topic",
                                                  "main", Existing::kContinue));
  EXPECT_EQ(plan.kind, PreflightPlan::Kind::kCreate);
  EXPECT_EQ(Snapshot(), before);
}

TEST_F(PreflightTest, ANewBranchStartsAtTheBase) {
  ASSERT_OK_AND_ASSIGN(PreflightPlan plan, Decide(runner_, lane_, "topic",
                                                  "main", Existing::kContinue));
  ASSERT_THAT(Apply(runner_, lane_, plan), IsOk());
  EXPECT_EQ(Git({"rev-parse", "--abbrev-ref", "HEAD"}), "topic");
  EXPECT_EQ(Git({"rev-parse", "topic"}), Git({"rev-parse", "main"}));
}

TEST_F(PreflightTest, ABranchWithCommitsTheBaseLacksIsContinuedNotReset) {
  MakeDivergedTopic();
  const std::string tip = Git({"rev-parse", "topic"});
  const std::string before = Snapshot();

  ASSERT_OK_AND_ASSIGN(PreflightPlan plan, Decide(runner_, lane_, "topic",
                                                  "main", Existing::kContinue));
  EXPECT_EQ(plan.kind, PreflightPlan::Kind::kContinue);
  EXPECT_EQ(plan.ahead, 1);
  EXPECT_EQ(Snapshot(), before);

  ASSERT_THAT(Apply(runner_, lane_, plan), IsOk());
  EXPECT_EQ(Git({"rev-parse", "--abbrev-ref", "HEAD"}), "topic");
  EXPECT_EQ(Git({"rev-parse", "topic"}), tip);
  EXPECT_EQ(Git({"log", "-1", "--format=%s", "topic"}), "topic work");
}

TEST_F(PreflightTest, TheRefusingPolicyRefusesABranchWithCommitsTheBaseLacks) {
  MakeDivergedTopic();
  const std::string before = Snapshot();
  EXPECT_THAT(
      Decide(runner_, lane_, "topic", "main", Existing::kRefuse),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("commits")));
  EXPECT_EQ(Snapshot(), before);
}

TEST_F(PreflightTest, AnUnknownBaseIsRefused) {
  EXPECT_THAT(
      Decide(runner_, lane_, "topic", "nowhere", Existing::kContinue),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("nowhere")));
}

TEST_F(PreflightTest, ANameGitCannotUseForABranchIsRefused) {
  EXPECT_THAT(
      Decide(runner_, lane_, "bad..name", "main", Existing::kContinue),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("bad..name")));
}

}  // namespace
}  // namespace dcfs::foreman
