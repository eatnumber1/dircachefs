// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/spool_runner.h"

#include <fcntl.h>
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/agents/spool.pb.h"

namespace dcfs::spool {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

// Limits the size of files this process writes for its lifetime (RLIMIT_FSIZE,
// setrlimit(2)); the SIGXFSZ it would raise is ignored so that a write past the
// limit returns EFBIG (signal(7)).
class FailWritesPastTheSizeLimit {
 public:
  explicit FailWritesPastTheSizeLimit(rlim_t bytes) {
    absl::StatusOr<struct rlimit> old = syscalls::getrlimit(RLIMIT_FSIZE);
    status_ = old.status();
    if (!old.ok()) {
      return;
    }
    old_limit_ = *old;
    old_handler_ = signal(SIGXFSZ, SIG_IGN);
    struct rlimit small = old_limit_;
    small.rlim_cur = bytes;
    status_ = syscalls::setrlimit(RLIMIT_FSIZE, small);
  }
  FailWritesPastTheSizeLimit(const FailWritesPastTheSizeLimit &) = delete;
  FailWritesPastTheSizeLimit &operator=(const FailWritesPastTheSizeLimit &) =
      delete;
  FailWritesPastTheSizeLimit(FailWritesPastTheSizeLimit &&) = delete;
  FailWritesPastTheSizeLimit &operator=(FailWritesPastTheSizeLimit &&) = delete;
  ~FailWritesPastTheSizeLimit() {
    syscalls::setrlimit(RLIMIT_FSIZE, old_limit_).IgnoreError();
    static_cast<void>(signal(SIGXFSZ, old_handler_));
  }

  const absl::Status &status() const { return status_; }

 private:
  absl::Status status_;
  struct rlimit old_limit_ = {};
  void (*old_handler_)(int) = SIG_DFL;
};

// Limits the descriptors this process may open to those below `limit`
// (RLIMIT_NOFILE, setrlimit(2)) for the helper's lifetime: an open past it
// fails with EMFILE.
class LimitOpenFiles {
 public:
  explicit LimitOpenFiles(rlim_t limit) {
    absl::StatusOr<struct rlimit> old = syscalls::getrlimit(RLIMIT_NOFILE);
    status_ = old.status();
    if (!old.ok()) {
      return;
    }
    old_limit_ = *old;
    struct rlimit small = old_limit_;
    small.rlim_cur = limit;
    status_ = syscalls::setrlimit(RLIMIT_NOFILE, small);
  }
  LimitOpenFiles(const LimitOpenFiles &) = delete;
  LimitOpenFiles &operator=(const LimitOpenFiles &) = delete;
  LimitOpenFiles(LimitOpenFiles &&) = delete;
  LimitOpenFiles &operator=(LimitOpenFiles &&) = delete;
  ~LimitOpenFiles() {
    syscalls::setrlimit(RLIMIT_NOFILE, old_limit_).IgnoreError();
  }

  const absl::Status &status() const { return status_; }

 private:
  absl::Status status_;
  struct rlimit old_limit_ = {};
};

// The client id used in the tests, in the <unix ns>-<pid>-<counter> shape
// (plan note docs/plan/notes/lane-containment-deploy-2026-10-31.md, section
// 8a), and the permissions and size bounds from spool_runner.cc / section 8a.
constexpr std::string_view kId = "1730412345123456789-4242-3";
constexpr std::string_view kSecondId = "1730412345123456789-4242-4";
constexpr mode_t kFileMode = 0644;
constexpr mode_t kDirMode = 0700;
constexpr size_t kOversizeRequestBytes = 4097;
constexpr size_t kMaxFilenameBytes = 255;
constexpr size_t kMaxBadStemBytes = 64;
constexpr size_t kMaxOutputTailBytes = 4096;
constexpr size_t kOversizeTailBytes = 8192;
constexpr std::string_view kCommitSha =
    "c0ffee0123456789c0ffee0123456789c0ffee01";
constexpr std::string_view kKeepFetchCommitSha =
    "feedface01234567feedface01234567feedface";
// Git SHA-256 object names are 64 hex digits (git documentation).
constexpr std::string_view kSha256CommitSha =
    "feedface01234567feedface01234567feedface01234567feedface01234567";

std::string MakeRequestJson(std::string_view id, std::string_view kind,
                            std::string_view lane, std::string_view branch,
                            std::string_view name = "") {
  std::string json =
      absl::StrCat(R"({"id":")", id, R"(","kind":")", kind, R"(","lane":")",
                   lane, R"(","branch":")", branch, "\"");
  if (!name.empty()) {
    absl::StrAppend(&json, R"(,"name":")", name, "\"");
  }
  absl::StrAppend(&json, "}");
  return json;
}

// A fake implementation of Operations that records calls in order and allows
// configuring outcomes and return values.
class FakeOperations : public Operations {
 public:
  FakeOperations() = default;
  FakeOperations(const FakeOperations &) = delete;
  FakeOperations &operator=(const FakeOperations &) = delete;
  FakeOperations(FakeOperations &&) = delete;
  FakeOperations &operator=(FakeOperations &&) = delete;
  ~FakeOperations() override = default;

  absl::StatusOr<bool> LaneIsClone(int /*lane*/) override {
    calls.emplace_back("LaneIsClone");
    return lane_is_clone;
  }

  absl::StatusOr<bool> LaneHasBranch(int /*lane*/,
                                     std::string_view /*branch*/) override {
    calls.emplace_back("LaneHasBranch");
    return lane_has_branch;
  }

  absl::StatusOr<bool> MainHasBranch(std::string_view branch) override {
    calls.emplace_back("MainHasBranch");
    if (!main_has_branch.ok()) return main_has_branch;
    if (branch == absl::StrCat("keep-", keep_branch_in_main)) {
      return true;
    }
    return main_has_branch;
  }

  absl::StatusOr<bool> IsFastForward(
      const SpoolRequest & /*request*/) override {
    calls.emplace_back("IsFastForward");
    return is_fast_forward;
  }

  absl::StatusOr<Outcome> MergeLaneCheck(
      const SpoolRequest & /*request*/) override {
    calls.emplace_back("MergeLaneCheck");
    if (on_merge_lane_check) on_merge_lane_check();
    if (!merge_lane_check_status.ok()) return merge_lane_check_status;
    return merge_lane_check_outcome;
  }

  Outcome MergeLaneMerge(const SpoolRequest & /*request*/) override {
    calls.emplace_back("MergeLaneMerge");
    if (on_merge_lane_merge) on_merge_lane_merge();
    return merge_lane_merge_outcome;
  }

  absl::Status PublishObjects(const SpoolRequest & /*request*/,
                              std::string_view commit) override {
    calls.emplace_back("PublishObjects");
    last_commit_published = commit;
    if (on_publish_objects) on_publish_objects();
    return publish_objects_status;
  }

  absl::Status FastForwardMain(const SpoolRequest & /*request*/,
                               std::string_view commit) override {
    calls.emplace_back("FastForwardMain");
    last_commit_fast_forwarded = commit;
    if (on_fast_forward_main) on_fast_forward_main();
    return fast_forward_main_status;
  }

  absl::StatusOr<std::string> KeepFetch(
      const SpoolRequest & /*request*/) override {
    calls.emplace_back("KeepFetch");
    if (on_keep_fetch) on_keep_fetch();
    if (!keep_fetch_status.ok()) {
      return keep_fetch_status;
    }
    return keep_fetch_commit;
  }

  absl::Status KeepRef(const SpoolRequest & /*request*/,
                       std::string_view commit) override {
    calls.emplace_back("KeepRef");
    last_commit_keep_ref = commit;
    if (on_keep_ref) on_keep_ref();
    return keep_ref_status;
  }

  absl::StatusOr<bool> MainHasObjects(const SpoolRequest & /*request*/,
                                      std::string_view commit) override {
    calls.emplace_back("MainHasObjects");
    last_commit_checked = commit;
    if (on_main_has_objects) on_main_has_objects();
    if (!cannot_tell.ok()) return cannot_tell;
    if (!main_has_objects_status.ok()) return main_has_objects_status;
    return main_has_objects;
  }

  absl::StatusOr<bool> MainAtCommit(const SpoolRequest & /*request*/,
                                    std::string_view commit) override {
    calls.emplace_back("MainAtCommit");
    last_commit_checked = commit;
    if (on_main_at_commit) on_main_at_commit();
    if (!cannot_tell.ok()) return cannot_tell;
    return main_at_commit;
  }

  absl::StatusOr<bool> MainHasKeepRef(const SpoolRequest & /*request*/,
                                      std::string_view commit) override {
    calls.emplace_back("MainHasKeepRef");
    last_commit_checked = commit;
    if (on_main_has_keep_ref) on_main_has_keep_ref();
    if (!cannot_tell.ok()) return cannot_tell;
    return main_has_keep_ref;
  }

  absl::AnyInvocable<void()> on_merge_lane_check;
  absl::AnyInvocable<void()> on_merge_lane_merge;
  absl::AnyInvocable<void()> on_publish_objects;
  absl::AnyInvocable<void()> on_fast_forward_main;
  absl::AnyInvocable<void()> on_keep_fetch;
  absl::AnyInvocable<void()> on_keep_ref;
  absl::AnyInvocable<void()> on_main_has_objects;
  absl::AnyInvocable<void()> on_main_at_commit;
  absl::AnyInvocable<void()> on_main_has_keep_ref;

  std::vector<std::string> calls;
  std::string last_commit_published;
  std::string last_commit_fast_forwarded;
  std::string last_commit_keep_ref;
  std::string last_commit_checked;

  absl::StatusOr<bool> lane_is_clone = true;
  absl::StatusOr<bool> lane_has_branch = true;
  absl::StatusOr<bool> main_has_branch = false;
  std::string keep_branch_in_main;

  absl::StatusOr<bool> is_fast_forward = true;
  Outcome merge_lane_check_outcome = {.ok = true, .tail = "check ok\n"};
  // The reset of the runner's checkout failed: no outcome.
  absl::Status merge_lane_check_status = absl::OkStatus();
  Outcome merge_lane_merge_outcome = {
      .ok = true, .tail = "merge ok\n", .commit = std::string(kCommitSha)};
  absl::Status publish_objects_status = absl::OkStatus();
  absl::Status fast_forward_main_status = absl::OkStatus();
  std::string keep_fetch_commit = std::string(kKeepFetchCommitSha);
  absl::Status keep_fetch_status = absl::OkStatus();
  absl::Status keep_ref_status = absl::OkStatus();

  bool main_has_objects = false;
  bool main_at_commit = false;
  bool main_has_keep_ref = false;
  // The error of every restart check: git could not tell.
  absl::Status cannot_tell = absl::OkStatus();
  // The error of MainHasObjects alone.
  absl::Status main_has_objects_status = absl::OkStatus();
};

class SpoolRunnerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(spool_dir_,
                         syscalls::mkdtemp("/tmp/spool_runner_test.XXXXXX"));
    incoming_dir_ = absl::StrCat(spool_dir_, "/incoming");
    work_dir_ = absl::StrCat(spool_dir_, "/work");
    answers_dir_ = absl::StrCat(spool_dir_, "/answers");

    ASSERT_THAT(syscalls::mkdir(incoming_dir_, kDirMode), IsOk());
    ASSERT_THAT(syscalls::mkdir(work_dir_, kDirMode), IsOk());
    ASSERT_THAT(syscalls::mkdir(answers_dir_, kDirMode), IsOk());
  }

  void TearDown() override { testonly::RemoveAll(spool_dir_); }

  static void WriteFile(std::string_view path, std::string_view content) {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fd,
        syscalls::open(path, O_WRONLY | O_CREAT | O_TRUNC, kFileMode));
    ASSERT_THAT(backing::Write(fd, content.data(), content.size()), IsOk());
    ASSERT_THAT(fd.Close(), IsOk());
  }

  void WriteIncoming(std::string_view name, std::string_view content) {
    WriteFile(absl::StrCat(incoming_dir_, "/", name), content);
  }

  void WriteWork(std::string_view name, std::string_view content) {
    WriteFile(absl::StrCat(work_dir_, "/", name), content);
  }

  void WriteAnswer(std::string_view name, std::string_view content) {
    WriteFile(absl::StrCat(answers_dir_, "/", name), content);
  }

  absl::StatusOr<std::string> ReadAnswer(std::string_view id) {
    std::string path = absl::StrCat(answers_dir_, "/", id, ".json");
    return testonly::ReadFileToString(path);
  }

  absl::StatusOr<std::string> ReadWork(std::string_view name) {
    std::string path = absl::StrCat(work_dir_, "/", name);
    return testonly::ReadFileToString(path);
  }

  void ReplaceWorkDirWithFile() {
    testonly::RemoveAll(work_dir_);
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor fd,
        syscalls::open(work_dir_, O_WRONLY | O_CREAT | O_TRUNC, kFileMode));
    ASSERT_THAT(fd.Close(), IsOk());
  }

  bool IncomingExists(std::string_view name) {
    std::string path = absl::StrCat(incoming_dir_, "/", name);
    return backing::Fstatat(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW).ok();
  }

  bool WorkExists(std::string_view name) {
    std::string path = absl::StrCat(work_dir_, "/", name);
    return backing::Fstatat(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW).ok();
  }

  bool AnswerExists(std::string_view id) {
    std::string path = absl::StrCat(answers_dir_, "/", id, ".json");
    return syscalls::stat(path).ok();
  }

  std::string spool_dir_;
  std::string incoming_dir_;
  std::string work_dir_;
  std::string answers_dir_;
};

// Destroy through base class to cover the virtual destructor.
TEST(SpoolRunnerInterfaceTest, VirtualDestructorCoveredThroughBase) {
  std::unique_ptr<Operations> ops = std::make_unique<FakeOperations>();
  EXPECT_NE(ops, nullptr);
  ops.reset();
}

TEST_F(SpoolRunnerTest, GrantedCheck) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));

  ASSERT_OK_AND_ASSIGN(bool ran, runner.RunOne());
  EXPECT_TRUE(ran);

  EXPECT_THAT(ops.calls, ElementsAre("LaneIsClone", "LaneHasBranch",
                                     "IsFastForward", "MergeLaneCheck"));

  ASSERT_OK_AND_ASSIGN(std::string answer_json, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer_json, R"("verdict":"granted")"));
  EXPECT_TRUE(absl::StrContains(answer_json, R"("output_tail":"check ok\n")"));

  EXPECT_FALSE(IncomingExists(absl::StrCat(kId, ".json")));
  EXPECT_FALSE(WorkExists(absl::StrCat(kId, ".json")));
}

TEST_F(SpoolRunnerTest, RefusedCheck) {
  FakeOperations ops;
  ops.merge_lane_check_outcome = {.ok = false,
                                  .tail = "check failed: syntax\n"};
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));

  ASSERT_OK_AND_ASSIGN(bool ran, runner.RunOne());
  EXPECT_TRUE(ran);

  ASSERT_OK_AND_ASSIGN(std::string answer_json, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer_json, R"("verdict":"refused")"));
  EXPECT_TRUE(absl::StrContains(answer_json,
                                R"("output_tail":"check failed: syntax\n")"));

  EXPECT_FALSE(IncomingExists(absl::StrCat(kId, ".json")));
  EXPECT_FALSE(WorkExists(absl::StrCat(kId, ".json")));
}

TEST_F(SpoolRunnerTest, CheckNotFastForwardRefusedWithoutMergeLaneCalls) {
  FakeOperations ops;
  ops.is_fast_forward = false;
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));

  ASSERT_OK_AND_ASSIGN(bool ran, runner.RunOne());
  EXPECT_TRUE(ran);

  EXPECT_THAT(ops.calls,
              ElementsAre("LaneIsClone", "LaneHasBranch", "IsFastForward"));

  ASSERT_OK_AND_ASSIGN(std::string answer_json, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer_json, R"("verdict":"refused")"));
  EXPECT_TRUE(absl::StrContains(
      answer_json, R"("reason":"tip is not a fast-forward of main: rebase")"));
}

TEST_F(SpoolRunnerTest, MergeNotFastForwardRefusedWithoutMergeLaneCalls) {
  FakeOperations ops;
  ops.is_fast_forward = false;
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "merge", "1", "feature"));

  ASSERT_OK_AND_ASSIGN(bool ran, runner.RunOne());
  EXPECT_TRUE(ran);

  EXPECT_THAT(ops.calls,
              ElementsAre("LaneIsClone", "LaneHasBranch", "IsFastForward"));

  ASSERT_OK_AND_ASSIGN(std::string answer_json, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer_json, R"("verdict":"refused")"));
  EXPECT_TRUE(absl::StrContains(
      answer_json, R"("reason":"tip is not a fast-forward of main: rebase")"));
}

TEST_F(SpoolRunnerTest, Step1RefusalBadJsonWithValidStemAnswersRefused) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"), "{not valid json");

  ASSERT_OK_AND_ASSIGN(bool ran, runner.RunOne());
  EXPECT_TRUE(ran);

  EXPECT_THAT(ops.calls, IsEmpty());

  ASSERT_OK_AND_ASSIGN(std::string answer_json, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer_json, R"("verdict":"refused")"));
  EXPECT_TRUE(absl::StrContains(answer_json, "not valid JSON"));

  EXPECT_FALSE(IncomingExists(absl::StrCat(kId, ".json")));
}

TEST_F(SpoolRunnerTest, Step1RefusalBadJsonWithInvalidStemMovedToWorkBad) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);

  std::string bad_name = "invalid_id_not_digits.json";
  WriteIncoming(bad_name, "{not valid json");

  ASSERT_OK_AND_ASSIGN(bool ran, runner.RunOne());
  EXPECT_TRUE(ran);

  EXPECT_THAT(ops.calls, IsEmpty());
  EXPECT_FALSE(IncomingExists(bad_name));
  EXPECT_TRUE(WorkExists("bad-invalid_id_not_digits"));
  EXPECT_FALSE(AnswerExists("invalid_id_not_digits"));
}

TEST_F(SpoolRunnerTest, Step1RefusalIdDoesNotMatchStem) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);

  // File stem is kSecondId, but request id is kId.
  WriteIncoming(absl::StrCat(kSecondId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));

  ASSERT_OK_AND_ASSIGN(bool ran, runner.RunOne());
  EXPECT_TRUE(ran);

  EXPECT_THAT(ops.calls, IsEmpty());

  ASSERT_OK_AND_ASSIGN(std::string answer_json, ReadAnswer(kSecondId));
  EXPECT_TRUE(absl::StrContains(answer_json, R"("verdict":"refused")"));
  EXPECT_TRUE(absl::StrContains(answer_json, "id must be the file's stem"));

  EXPECT_FALSE(IncomingExists(absl::StrCat(kSecondId, ".json")));
}

TEST_F(SpoolRunnerTest,
       Step1RefusalIdDoesNotMatchStemInvalidStemMovedToWorkBad) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);

  std::string bad_name = "invalid_stem_underscores.json";
  WriteIncoming(bad_name, MakeRequestJson(kId, "check", "1", "feature"));

  ASSERT_OK_AND_ASSIGN(bool ran, runner.RunOne());
  EXPECT_TRUE(ran);

  EXPECT_THAT(ops.calls, IsEmpty());
  EXPECT_FALSE(IncomingExists(bad_name));
  EXPECT_TRUE(WorkExists("bad-invalid_stem_underscores"));
}

TEST_F(SpoolRunnerTest, Step1RefusalLaneNotClone) {
  FakeOperations ops;
  ops.lane_is_clone = false;
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));

  ASSERT_OK_AND_ASSIGN(bool ran, runner.RunOne());
  EXPECT_TRUE(ran);

  EXPECT_THAT(ops.calls, ElementsAre("LaneIsClone"));

  ASSERT_OK_AND_ASSIGN(std::string answer_json, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer_json, R"("verdict":"refused")"));
  EXPECT_TRUE(absl::StrContains(answer_json, "lane-1 is not a clone"));
}

TEST_F(SpoolRunnerTest, Step1RefusalBranchMissing) {
  FakeOperations ops;
  ops.lane_has_branch = false;
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));

  ASSERT_OK_AND_ASSIGN(bool ran, runner.RunOne());
  EXPECT_TRUE(ran);

  EXPECT_THAT(ops.calls, ElementsAre("LaneIsClone", "LaneHasBranch"));

  ASSERT_OK_AND_ASSIGN(std::string answer_json, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer_json, R"("verdict":"refused")"));
  EXPECT_TRUE(absl::StrContains(answer_json, "lane-1 has no branch feature"));
}

TEST_F(SpoolRunnerTest, Step1RefusalKeepRefExists) {
  FakeOperations ops;
  ops.keep_branch_in_main = "saved";
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "keep_ref", "1", "feature", "saved"));

  ASSERT_OK_AND_ASSIGN(bool ran, runner.RunOne());
  EXPECT_TRUE(ran);

  EXPECT_THAT(ops.calls,
              ElementsAre("LaneIsClone", "LaneHasBranch", "MainHasBranch"));

  ASSERT_OK_AND_ASSIGN(std::string answer_json, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer_json, R"("verdict":"refused")"));
  EXPECT_TRUE(
      absl::StrContains(answer_json, "main already has a branch keep-saved"));
}

TEST_F(SpoolRunnerTest, MergeHappyPathFullRun) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "merge", "1", "feature"));

  ASSERT_OK_AND_ASSIGN(bool ran, runner.RunOne());
  EXPECT_TRUE(ran);

  EXPECT_THAT(ops.calls,
              ElementsAre("LaneIsClone", "LaneHasBranch", "IsFastForward",
                          "MergeLaneCheck", "MergeLaneMerge", "PublishObjects",
                          "FastForwardMain"));
  EXPECT_EQ(ops.last_commit_published, kCommitSha);
  EXPECT_EQ(ops.last_commit_fast_forwarded, kCommitSha);

  ASSERT_OK_AND_ASSIGN(std::string answer_json, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer_json, R"("verdict":"granted")"));
  EXPECT_TRUE(absl::StrContains(answer_json, R"("output_tail":"merge ok\n")"));

  EXPECT_FALSE(IncomingExists(absl::StrCat(kId, ".json")));
  EXPECT_FALSE(WorkExists(absl::StrCat(kId, ".json")));
}

TEST_F(SpoolRunnerTest, FailingMergeCheckLeavesLaterCallsUnmade) {
  FakeOperations ops;
  ops.merge_lane_check_outcome = {.ok = false, .tail = "check error\n"};
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "merge", "1", "feature"));

  ASSERT_OK_AND_ASSIGN(bool ran, runner.RunOne());
  EXPECT_TRUE(ran);

  EXPECT_THAT(ops.calls, ElementsAre("LaneIsClone", "LaneHasBranch",
                                     "IsFastForward", "MergeLaneCheck"));

  ASSERT_OK_AND_ASSIGN(std::string answer_json, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer_json, R"("verdict":"refused")"));
  EXPECT_TRUE(absl::StrContains(answer_json, "check error"));
}

TEST_F(SpoolRunnerTest, FailingMergeMergeLeavesLaterCallsUnmadeMainUntouched) {
  FakeOperations ops;
  ops.merge_lane_merge_outcome = {.ok = false, .tail = "merge error\n"};
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "merge", "1", "feature"));

  ASSERT_OK_AND_ASSIGN(bool ran, runner.RunOne());
  EXPECT_TRUE(ran);

  EXPECT_THAT(ops.calls,
              ElementsAre("LaneIsClone", "LaneHasBranch", "IsFastForward",
                          "MergeLaneCheck", "MergeLaneMerge"));

  ASSERT_OK_AND_ASSIGN(std::string answer_json, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer_json, R"("verdict":"refused")"));
  EXPECT_TRUE(absl::StrContains(answer_json, "merge error"));
}

TEST_F(SpoolRunnerTest,
       FailingPublishObjectsLeavesFastForwardUnmadeAndUnanswered) {
  FakeOperations ops;
  ops.publish_objects_status =
      absl::InternalError("fetch failed: network error");
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "merge", "1", "feature"));

  EXPECT_FALSE(runner.RunOne().ok());

  EXPECT_THAT(ops.calls, ElementsAre("LaneIsClone", "LaneHasBranch",
                                     "IsFastForward", "MergeLaneCheck",
                                     "MergeLaneMerge", "PublishObjects"));

  EXPECT_FALSE(AnswerExists(kId));
  EXPECT_TRUE(WorkExists(absl::StrCat(kId, ".json")));
}

TEST_F(SpoolRunnerTest, FailingFastForwardMainLeavesUnansweredForRetry) {
  FakeOperations ops;
  ops.fast_forward_main_status =
      absl::InternalError("merge --ff-only conflict");
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "merge", "1", "feature"));

  EXPECT_FALSE(runner.RunOne().ok());

  EXPECT_THAT(ops.calls,
              ElementsAre("LaneIsClone", "LaneHasBranch", "IsFastForward",
                          "MergeLaneCheck", "MergeLaneMerge", "PublishObjects",
                          "FastForwardMain"));

  EXPECT_FALSE(AnswerExists(kId));
  EXPECT_TRUE(WorkExists(absl::StrCat(kId, ".json")));
}

TEST_F(SpoolRunnerTest, KeepRefHappyPath) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "keep_ref", "1", "feature", "myref"));

  ASSERT_OK_AND_ASSIGN(bool ran, runner.RunOne());
  EXPECT_TRUE(ran);

  EXPECT_THAT(ops.calls, ElementsAre("LaneIsClone", "LaneHasBranch",
                                     "MainHasBranch", "KeepFetch", "KeepRef"));
  EXPECT_EQ(ops.last_commit_keep_ref, kKeepFetchCommitSha);

  ASSERT_OK_AND_ASSIGN(std::string answer_json, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer_json, R"("verdict":"granted")"));

  EXPECT_FALSE(IncomingExists(absl::StrCat(kId, ".json")));
  EXPECT_FALSE(WorkExists(absl::StrCat(kId, ".json")));
}

TEST_F(SpoolRunnerTest, KeepRefFailingKeepFetchLeavesKeepRefUnmade) {
  FakeOperations ops;
  ops.keep_fetch_status = absl::InternalError("fetch failed");
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "keep_ref", "1", "feature", "myref"));

  ASSERT_OK_AND_ASSIGN(bool ran, runner.RunOne());
  EXPECT_TRUE(ran);

  EXPECT_THAT(ops.calls, ElementsAre("LaneIsClone", "LaneHasBranch",
                                     "MainHasBranch", "KeepFetch"));

  ASSERT_OK_AND_ASSIGN(std::string answer_json, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer_json, R"("verdict":"refused")"));
  EXPECT_TRUE(absl::StrContains(answer_json, "KeepFetch failed"));
}

TEST_F(SpoolRunnerTest, KeepRefFailingKeepRefLeavesUnansweredForRetry) {
  FakeOperations ops;
  ops.keep_ref_status = absl::InternalError("update-ref failed");
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "keep_ref", "1", "feature", "myref"));

  EXPECT_FALSE(runner.RunOne().ok());

  EXPECT_THAT(ops.calls, ElementsAre("LaneIsClone", "LaneHasBranch",
                                     "MainHasBranch", "KeepFetch", "KeepRef"));

  EXPECT_FALSE(AnswerExists(kId));
  EXPECT_TRUE(WorkExists(absl::StrCat(kId, ".json")));
}

TEST_F(SpoolRunnerTest, ProcessesSmallestNameFirst) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);

  // Write two files: "100-1-1.json" and "050-1-1.json"
  WriteIncoming("100-1-1.json", MakeRequestJson("100-1-1", "check", "1", "b1"));
  WriteIncoming("050-1-1.json", MakeRequestJson("050-1-1", "check", "1", "b2"));

  ASSERT_OK_AND_ASSIGN(bool ran1, runner.RunOne());
  EXPECT_TRUE(ran1);
  EXPECT_TRUE(AnswerExists("050-1-1"));
  EXPECT_FALSE(AnswerExists("100-1-1"));

  ASSERT_OK_AND_ASSIGN(bool ran2, runner.RunOne());
  EXPECT_TRUE(ran2);
  EXPECT_TRUE(AnswerExists("100-1-1"));

  ASSERT_OK_AND_ASSIGN(bool ran3, runner.RunOne());
  EXPECT_FALSE(ran3);
}

TEST_F(SpoolRunnerTest, HiddenTmpFileIsIgnored) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);

  WriteIncoming(".something.tmp", "temp data");

  ASSERT_OK_AND_ASSIGN(bool ran, runner.RunOne());
  EXPECT_FALSE(ran);
  EXPECT_TRUE(IncomingExists(".something.tmp"));
}

struct CrashRecoveryCase {
  std::string stop_after_stage;
  bool main_at_commit;
  bool main_has_objects;
  std::string expected_verdict;
  std::string expected_reason_substring;
  std::vector<std::string> expected_calls;
};

TEST_F(SpoolRunnerTest, TableDrivenCrashRecovery) {
  CrashRecoveryCase cases[] = {
      // 1. Crash after published with no objects in main (PublishObjects never
      // ran): refused
      {.stop_after_stage = "published",
       .main_at_commit = false,
       .main_has_objects = false,
       .expected_verdict = "refused",
       .expected_reason_substring =
           "the runner restarted; main is unchanged; submit again",
       .expected_calls = {"MainAtCommit", "MainHasObjects"}},
      // 2. Crash after published with objects in main: Completes fast forward
      {.stop_after_stage = "published",
       .main_at_commit = false,
       .main_has_objects = true,
       .expected_verdict = "granted",
       .expected_reason_substring = "",
       .expected_calls = {"MainAtCommit", "MainHasObjects", "FastForwardMain"}},
      // 3. Crash after published with main at commit: granted without FF
      {.stop_after_stage = "published",
       .main_at_commit = true,
       .main_has_objects = true,
       .expected_verdict = "granted",
       .expected_reason_substring = "",
       .expected_calls = {"MainAtCommit"}},
      // 4. Crash after merged: main at commit -> granted without re-merge
      {.stop_after_stage = "merged",
       .main_at_commit = true,
       .main_has_objects = true,
       .expected_verdict = "granted",
       .expected_reason_substring = "",
       .expected_calls = {"MainAtCommit"}},
      // 5. Crash after taken: main unchanged -> refused with no operation calls
      {.stop_after_stage = "taken",
       .main_at_commit = false,
       .main_has_objects = false,
       .expected_verdict = "refused",
       .expected_reason_substring =
           "the runner restarted; main is unchanged; submit again",
       .expected_calls = {}},
      // 6. Crash after checked: main unchanged -> refused with no operation
      // calls
      {.stop_after_stage = "checked",
       .main_at_commit = false,
       .main_has_objects = false,
       .expected_verdict = "refused",
       .expected_reason_substring =
           "the runner restarted; main is unchanged; submit again",
       .expected_calls = {}},
      // 7. Crash after fetched with no objects in main -> refused
      {.stop_after_stage = "fetched",
       .main_at_commit = false,
       .main_has_objects = false,
       .expected_verdict = "refused",
       .expected_reason_substring =
           "the runner restarted; main is unchanged; submit again",
       .expected_calls = {"MainAtCommit"}},
      // 8. Crash after fetched with objects in main: stage fetched never
      // published -> refused
      {.stop_after_stage = "fetched",
       .main_at_commit = false,
       .main_has_objects = true,
       .expected_verdict = "refused",
       .expected_reason_substring =
           "the runner restarted; main is unchanged; submit again",
       .expected_calls = {"MainAtCommit"}},
  };

  for (size_t i = 0; i < std::size(cases); ++i) {
    auto &tc = cases[i];
    std::string case_id = absl::StrCat("1730000000000000000-1-", i);

    FakeOperations ops1;
    RunnerOptions opts1{.stop_after_stage = tc.stop_after_stage};
    Runner runner1(spool_dir_, ops1, opts1);

    WriteIncoming(absl::StrCat(case_id, ".json"),
                  MakeRequestJson(case_id, "merge", "1", "feature"));

    // RunOne stops after the recorded stage.
    absl::StatusOr<bool> ran = runner1.RunOne();
    EXPECT_THAT(ran, StatusIs(absl::StatusCode::kAborted));
    EXPECT_TRUE(WorkExists(absl::StrCat(case_id, ".json")));
    EXPECT_FALSE(AnswerExists(case_id));

    // Fresh runner recovers from main's state.
    FakeOperations ops2;
    ops2.main_at_commit = tc.main_at_commit;
    ops2.main_has_objects = tc.main_has_objects;
    Runner runner2(spool_dir_, ops2);

    ASSERT_THAT(runner2.Recover(), IsOk());

    ASSERT_OK_AND_ASSIGN(std::string answer_json, ReadAnswer(case_id));
    EXPECT_TRUE(absl::StrContains(
        answer_json,
        absl::StrCat(R"("verdict":")", tc.expected_verdict, "\"")));
    if (!tc.expected_reason_substring.empty()) {
      EXPECT_TRUE(absl::StrContains(answer_json, tc.expected_reason_substring));
    }

    EXPECT_THAT(ops2.calls, ::testing::ElementsAreArray(tc.expected_calls));
    if (tc.stop_after_stage == "published" || tc.stop_after_stage == "merged") {
      EXPECT_EQ(ops2.last_commit_checked, kCommitSha);
    }
    if (absl::c_linear_search(tc.expected_calls, "FastForwardMain")) {
      EXPECT_EQ(ops2.last_commit_fast_forwarded, kCommitSha);
    }

    // Cleaned up.
    EXPECT_FALSE(IncomingExists(absl::StrCat(case_id, ".json")));
    EXPECT_FALSE(WorkExists(absl::StrCat(case_id, ".json")));
  }
}

TEST_F(SpoolRunnerTest,
       CrashRecoveryFastForwardMainFailsLeavesWorkRecordUnanswered) {
  FakeOperations ops1;
  RunnerOptions opts1{.stop_after_stage = "published"};
  Runner runner1(spool_dir_, ops1, opts1);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "merge", "1", "feature"));

  EXPECT_THAT(runner1.RunOne(), StatusIs(absl::StatusCode::kAborted));

  FakeOperations ops2;
  ops2.main_has_objects = true;
  ops2.fast_forward_main_status =
      absl::InternalError("recovery merge conflict");
  Runner runner2(spool_dir_, ops2);
  EXPECT_FALSE(runner2.Recover().ok());

  EXPECT_FALSE(AnswerExists(kId));
  EXPECT_TRUE(WorkExists(absl::StrCat(kId, ".json")));
}

// A check whose reset of the runner's checkout fails stops the runner, a
// check request and a merge request alike: the request stays in incoming/,
// unanswered, for the operator.
TEST_F(SpoolRunnerTest, AFailedResetOfTheRunnersCheckoutStopsTheRunner) {
  for (std::string_view kind : {"check", "merge"}) {
    WriteIncoming(absl::StrCat(kId, ".json"),
                  MakeRequestJson(kId, kind, "1", "feature"));
    FakeOperations ops;
    ops.merge_lane_check_status =
        absl::FailedPreconditionError("index.lock exists");
    Runner runner(spool_dir_, ops);
    EXPECT_THAT(runner.RunOne(), StatusIs(absl::StatusCode::kFailedPrecondition,
                                          HasSubstr("index.lock exists")))
        << kind;
    EXPECT_FALSE(AnswerExists(kId));
    EXPECT_TRUE(IncomingExists(absl::StrCat(kId, ".json")));
  }
}

// A restart check that cannot tell (git could not run) fails the restart for
// that record, which stays unanswered: a merged, published or keep-fetched
// record is never refused on a guess (R9).
TEST_F(SpoolRunnerTest, ARestartCheckThatCannotTellAnswersNothing) {
  struct Case {
    std::string record;
    std::vector<std::string> calls;
  };
  std::string merge = absl::StrCat(R"(","kind":"merge","lane":"1",)",
                                   R"("branch":"b","commit":")", kCommitSha);
  Case cases[] = {
      {.record = absl::StrCat(R"({"id":")", kId, R"(","stage":"merged)", merge,
                              R"("})"),
       .calls = {"MainAtCommit"}},
      {.record = absl::StrCat(R"({"id":")", kId, R"(","stage":"published)",
                              merge, R"("})"),
       .calls = {"MainAtCommit"}},
      {.record = absl::StrCat(R"({"id":")", kId,
                              R"(","stage":"keep_fetched","kind":"keep_ref",)",
                              R"("lane":"1","branch":"b","name":"n",)",
                              R"("commit":")", kCommitSha, R"("})"),
       .calls = {"MainHasKeepRef"}},
  };
  for (const Case &tc : cases) {
    WriteWork(absl::StrCat(kId, ".json"), tc.record);
    FakeOperations ops;
    ops.cannot_tell = absl::FailedPreconditionError("git could not tell");
    Runner runner(spool_dir_, ops);
    EXPECT_THAT(runner.Recover(), StatusIs(absl::StatusCode::kDataLoss,
                                           HasSubstr("git could not tell")))
        << tc.record;
    EXPECT_THAT(ops.calls, ::testing::ElementsAreArray(tc.calls));
    EXPECT_FALSE(AnswerExists(kId));
    EXPECT_TRUE(WorkExists(absl::StrCat(kId, ".json")));
  }
}

// The published record of a main not at the commit: the check of its objects
// that cannot tell fails the restart too.
TEST_F(SpoolRunnerTest, ARestartThatCannotTellWhetherMainHasTheObjectsStops) {
  WriteWork(
      absl::StrCat(kId, ".json"),
      absl::StrCat(R"({"id":")", kId, R"(","stage":"published","commit":")",
                   kCommitSha, R"(","kind":"merge","lane":"1","branch":"b"})"));
  FakeOperations ops;
  ops.main_has_objects_status =
      absl::FailedPreconditionError("git could not tell");
  Runner runner(spool_dir_, ops);
  EXPECT_THAT(runner.Recover(), StatusIs(absl::StatusCode::kDataLoss,
                                         HasSubstr("git could not tell")));
  EXPECT_THAT(ops.calls, ElementsAre("MainAtCommit", "MainHasObjects"));
  EXPECT_FALSE(AnswerExists(kId));
}

// A fast-forward that a restart cannot finish (a runner killed inside `git
// merge` leaves main's files part way to the commit): the error says who must
// act, and nothing is answered.
TEST_F(SpoolRunnerTest,
       ARestartThatCannotFinishTheFastForwardNamesTheOperator) {
  FakeOperations ops;
  ops.main_has_objects = true;
  ops.fast_forward_main_status =
      absl::FailedPreconditionError("main has an uncommitted change: M a.txt");
  WriteWork(
      absl::StrCat(kId, ".json"),
      absl::StrCat(R"({"id":")", kId, R"(","stage":"published","commit":")",
                   kCommitSha, R"(","kind":"merge","lane":"1","branch":"b"})"));
  Runner runner(spool_dir_, ops);

  EXPECT_THAT(runner.Recover(),
              StatusIs(absl::StatusCode::kDataLoss,
                       AllOf(HasSubstr("the operator must"),
                             HasSubstr("uncommitted change: M a.txt"))));
  EXPECT_FALSE(AnswerExists(kId));
}

TEST_F(SpoolRunnerTest, CrashRecoveryCheckKindRefuses) {
  FakeOperations ops1;
  RunnerOptions opts1{.stop_after_stage = "taken"};
  Runner runner1(spool_dir_, ops1, opts1);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));

  EXPECT_THAT(runner1.RunOne(), StatusIs(absl::StatusCode::kAborted));
  EXPECT_TRUE(WorkExists(absl::StrCat(kId, ".json")));

  FakeOperations ops2;
  Runner runner2(spool_dir_, ops2);
  ASSERT_THAT(runner2.Recover(), IsOk());

  ASSERT_OK_AND_ASSIGN(std::string answer_json, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer_json, R"("verdict":"refused")"));
  EXPECT_TRUE(
      absl::StrContains(answer_json, "the runner restarted; ask again"));
}

TEST_F(SpoolRunnerTest, CrashRecoveryKeepRefWithMainHasKeepRef) {
  FakeOperations ops1;
  RunnerOptions opts1{.stop_after_stage = "keep_fetched"};
  Runner runner1(spool_dir_, ops1, opts1);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "keep_ref", "1", "feature", "name1"));

  EXPECT_THAT(runner1.RunOne(), StatusIs(absl::StatusCode::kAborted));
  EXPECT_TRUE(WorkExists(absl::StrCat(kId, ".json")));

  FakeOperations ops2;
  ops2.main_has_keep_ref = true;
  Runner runner2(spool_dir_, ops2);
  ASSERT_THAT(runner2.Recover(), IsOk());
  EXPECT_EQ(ops2.last_commit_checked, kKeepFetchCommitSha);

  ASSERT_OK_AND_ASSIGN(std::string answer_json, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer_json, R"("verdict":"granted")"));
}

TEST_F(SpoolRunnerTest,
       CrashRecoveryKeepRefWithMainHasObjectsCompletesKeepRef) {
  FakeOperations ops1;
  RunnerOptions opts1{.stop_after_stage = "keep_fetched"};
  Runner runner1(spool_dir_, ops1, opts1);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "keep_ref", "1", "feature", "name1"));

  EXPECT_THAT(runner1.RunOne(), StatusIs(absl::StatusCode::kAborted));
  EXPECT_TRUE(WorkExists(absl::StrCat(kId, ".json")));

  FakeOperations ops2;
  ops2.main_has_keep_ref = false;
  ops2.main_has_objects = true;
  Runner runner2(spool_dir_, ops2);
  ASSERT_THAT(runner2.Recover(), IsOk());

  EXPECT_TRUE(absl::c_linear_search(ops2.calls, "KeepRef"));
  EXPECT_EQ(ops2.last_commit_keep_ref, kKeepFetchCommitSha);
  ASSERT_OK_AND_ASSIGN(std::string answer_json, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer_json, R"("verdict":"granted")"));
}

TEST_F(SpoolRunnerTest,
       CrashRecoveryKeepRefFailingKeepRefLeavesWorkRecordUnanswered) {
  FakeOperations ops1;
  RunnerOptions opts1{.stop_after_stage = "keep_fetched"};
  Runner runner1(spool_dir_, ops1, opts1);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "keep_ref", "1", "feature", "name1"));

  EXPECT_THAT(runner1.RunOne(), StatusIs(absl::StatusCode::kAborted));

  FakeOperations ops2;
  ops2.main_has_keep_ref = false;
  ops2.main_has_objects = true;
  ops2.keep_ref_status = absl::InternalError("recovery update-ref failed");
  Runner runner2(spool_dir_, ops2);
  EXPECT_FALSE(runner2.Recover().ok());

  EXPECT_FALSE(AnswerExists(kId));
  EXPECT_TRUE(WorkExists(absl::StrCat(kId, ".json")));
}

TEST_F(SpoolRunnerTest, CrashRecoveryKeepRefWithoutObjectsRefuses) {
  FakeOperations ops1;
  RunnerOptions opts1{.stop_after_stage = "taken"};
  Runner runner1(spool_dir_, ops1, opts1);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "keep_ref", "1", "feature", "name1"));

  EXPECT_THAT(runner1.RunOne(), StatusIs(absl::StatusCode::kAborted));
  EXPECT_TRUE(WorkExists(absl::StrCat(kId, ".json")));

  FakeOperations ops2;
  ops2.main_has_keep_ref = false;
  ops2.main_has_objects = false;
  Runner runner2(spool_dir_, ops2);
  ASSERT_THAT(runner2.Recover(), IsOk());

  ASSERT_OK_AND_ASSIGN(std::string answer_json, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer_json, R"("verdict":"refused")"));
  EXPECT_TRUE(absl::StrContains(
      answer_json, "the runner restarted; main is unchanged; submit again"));
}

TEST_F(SpoolRunnerTest, AnsweredRequestIsNotAnsweredTwice) {
  // Simulate crash during cleanup where answer is already durable.
  WriteAnswer(absl::StrCat(kId, ".json"),
              R"({"id":")" + std::string(kId) +
                  R"(","verdict":"granted","output_tail":"prior\n"})");
  WriteWork(absl::StrCat(kId, ".json"),
            R"({"id":")" + std::string(kId) +
                R"(","stage":"answered","commit":")" + std::string(kCommitSha) +
                R"("})");

  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  ASSERT_THAT(runner.Recover(), IsOk());

  EXPECT_THAT(ops.calls, IsEmpty());
  ASSERT_OK_AND_ASSIGN(std::string answer_json, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer_json, "prior"));
  EXPECT_FALSE(WorkExists(absl::StrCat(kId, ".json")));
}

TEST_F(SpoolRunnerTest, WorkRecordAsDirectoryMovedToBad) {
  ASSERT_THAT(
      syscalls::mkdir(absl::StrCat(work_dir_, "/dir_record.json"), kDirMode),
      IsOk());

  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  EXPECT_FALSE(runner.Recover().ok());
  EXPECT_TRUE(WorkExists("bad-dir_record"));
}

TEST_F(SpoolRunnerTest, UnreadableWorkRecordMovedToBadAndLogged) {
  WriteWork("corrupt_record.json", "{corrupt json without closing brace");

  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  absl::Status status = runner.Recover();
  EXPECT_FALSE(status.ok());
  EXPECT_TRUE(absl::StrContains(status.ToString(), "unreadable work record"));

  EXPECT_FALSE(WorkExists("corrupt_record.json"));
  EXPECT_TRUE(WorkExists("bad-corrupt_record"));
}

TEST_F(SpoolRunnerTest, EnsureSpoolDirectoriesCreatesDirectoriesWhenMissing) {
  ASSERT_OK_AND_ASSIGN(std::string empty_spool,
                       syscalls::mkdtemp("/tmp/spool_empty.XXXXXX"));
  FakeOperations ops;
  Runner runner(empty_spool, ops);

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(false));
  EXPECT_TRUE(syscalls::stat(absl::StrCat(empty_spool, "/incoming")).ok());
  EXPECT_TRUE(syscalls::stat(absl::StrCat(empty_spool, "/work")).ok());
  EXPECT_TRUE(syscalls::stat(absl::StrCat(empty_spool, "/answers")).ok());

  testonly::RemoveAll(empty_spool);
}

TEST_F(SpoolRunnerTest, EnsureSpoolDirectoriesFailsOnInvalidPath) {
  FakeOperations ops;
  Runner runner("/dev/null/not_a_dir", ops);
  EXPECT_FALSE(runner.RunOne().ok());
  EXPECT_FALSE(runner.Recover().ok());
}

TEST_F(SpoolRunnerTest, RecoverFailsWhenWorkDirIsNotDirectory) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  testonly::RemoveAll(work_dir_);
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      syscalls::open(work_dir_, O_WRONLY | O_CREAT | O_TRUNC, kFileMode));
  ASSERT_THAT(fd.Close(), IsOk());
  EXPECT_FALSE(runner.Recover().ok());
}

TEST_F(SpoolRunnerTest, IncomingEntryDirectoryMovedToBadAndQueueContinues) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  ASSERT_THAT(
      syscalls::mkdir(absl::StrCat(incoming_dir_, "/0000-subdir"), kDirMode),
      IsOk());
  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  EXPECT_FALSE(IncomingExists("0000-subdir"));
  EXPECT_TRUE(WorkExists("bad-0000-subdir"));

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  EXPECT_TRUE(AnswerExists(kId));
}

TEST_F(SpoolRunnerTest, RecoverAndRunPropagatesRunOneError) {
  FakeOperations ops;
  ops.publish_objects_status = absl::InternalError("disk failure");
  Runner runner(spool_dir_, ops);
  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "merge", "1", "feature"));
  EXPECT_FALSE(runner.RecoverAndRun().ok());
}

TEST_F(SpoolRunnerTest,
       LoadWorkRecordWithEmptyStageAndIncomingRequestMovesToBad) {
  WriteWork(absl::StrCat(kId, ".json"),
            R"({"id":")" + std::string(kId) + R"(","stage":""})");
  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));

  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  EXPECT_FALSE(runner.Recover().ok());
  EXPECT_TRUE(WorkExists(absl::StrCat("bad-", kId)));
}

TEST_F(SpoolRunnerTest, RecoverWorkFileWithoutJsonExtension) {
  WriteWork("non_json_work_file", "invalid json");

  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  EXPECT_FALSE(runner.Recover().ok());
  EXPECT_TRUE(WorkExists("bad-non_json_work_file"));
}

TEST_F(SpoolRunnerTest, ListDirectoryFailsWhenPathIsNotDirectory) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  testonly::RemoveAll(incoming_dir_);
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      syscalls::open(incoming_dir_, O_WRONLY | O_CREAT | O_TRUNC, kFileMode));
  ASSERT_THAT(fd.Close(), IsOk());
  EXPECT_FALSE(runner.RunOne().ok());
}

TEST_F(SpoolRunnerTest, MergeLaneCheckFailingWithEmptyTailUsesDefaultMessage) {
  FakeOperations ops;
  ops.merge_lane_check_outcome = {.ok = false, .tail = ""};
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  ASSERT_OK_AND_ASSIGN(std::string answer, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer, "merge_lane --check failed"));
}

TEST_F(SpoolRunnerTest,
       MergeLaneCheckInMergeFailingWithEmptyTailUsesDefaultMessage) {
  FakeOperations ops;
  ops.merge_lane_check_outcome = {.ok = false, .tail = ""};
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "merge", "1", "feature"));

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  ASSERT_OK_AND_ASSIGN(std::string answer, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer, "merge_lane --check failed"));
}

TEST_F(SpoolRunnerTest, MergeLaneMergeFailingWithEmptyTailUsesDefaultMessage) {
  FakeOperations ops;
  ops.merge_lane_merge_outcome = {.ok = false, .tail = ""};
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "merge", "1", "feature"));

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  ASSERT_OK_AND_ASSIGN(std::string answer, ReadAnswer(kId));
  EXPECT_TRUE(
      absl::StrContains(answer, "merge_lane failed; main is untouched"));
}

TEST_F(SpoolRunnerTest, CheckStopsAfterStageChecked) {
  FakeOperations ops;
  RunnerOptions opts{.stop_after_stage = "checked"};
  Runner runner(spool_dir_, ops, opts);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));

  EXPECT_THAT(runner.RunOne(), StatusIs(absl::StatusCode::kAborted));
}

TEST_F(SpoolRunnerTest, MergeStopsAfterStageAnswered) {
  FakeOperations ops1;
  RunnerOptions opts1{.stop_after_stage = "answered"};
  Runner runner1(spool_dir_, ops1, opts1);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "merge", "1", "feature"));

  EXPECT_THAT(runner1.RunOne(), StatusIs(absl::StatusCode::kAborted));
  EXPECT_TRUE(WorkExists(absl::StrCat(kId, ".json")));
  EXPECT_FALSE(AnswerExists(kId));

  // Fresh runner recovers: main is at commit, completes cleanly without
  // re-merge.
  FakeOperations ops2;
  ops2.main_at_commit = true;
  ops2.main_has_objects = true;
  Runner runner2(spool_dir_, ops2);
  ASSERT_THAT(runner2.Recover(), IsOk());

  EXPECT_THAT(ops2.calls, ElementsAre("MainAtCommit"));
  ASSERT_OK_AND_ASSIGN(std::string answer, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer, "granted"));
  EXPECT_FALSE(WorkExists(absl::StrCat(kId, ".json")));
  EXPECT_FALSE(IncomingExists(absl::StrCat(kId, ".json")));
}

// A record at "merged" or "answered" says the fast-forward happened, and main
// is not at the commit: something else moved main while the runner was down,
// or its ref update was lost. "main is unchanged" would be a guess, and the
// refusal would say it to the lane: the restart stops (fail-stop, R9) with the
// record kept, for the operator.
TEST_F(SpoolRunnerTest, ARestartAfterTheMergeWithMainNotAtTheCommitFailsStop) {
  for (std::string_view stage : {"merged", "answered"}) {
    std::string id = absl::StrCat("1730000000000000000-5-", stage.size());
    FakeOperations ops1;
    Runner runner1(spool_dir_, ops1, {.stop_after_stage = std::string(stage)});
    WriteIncoming(absl::StrCat(id, ".json"),
                  MakeRequestJson(id, "merge", "1", "feature"));
    ASSERT_THAT(runner1.RunOne(), StatusIs(absl::StatusCode::kAborted));

    FakeOperations ops2;
    ops2.main_at_commit = false;
    Runner runner2(spool_dir_, ops2);
    EXPECT_THAT(runner2.Recover(),
                StatusIs(absl::StatusCode::kDataLoss, HasSubstr(stage)))
        << stage;

    EXPECT_THAT(ops2.calls, ElementsAre("MainAtCommit")) << stage;
    EXPECT_FALSE(AnswerExists(id)) << stage;
    EXPECT_TRUE(WorkExists(absl::StrCat(id, ".json"))) << stage;
    // The next restart stops the same way: the record is still there.
    FakeOperations ops3;
    Runner runner3(spool_dir_, ops3);
    EXPECT_THAT(runner3.Recover(), StatusIs(absl::StatusCode::kDataLoss))
        << stage;
    // The operator's: remove the record, as the next test iteration needs.
    syscalls::unlink(absl::StrCat(work_dir_, "/", id, ".json")).IgnoreError();
    syscalls::unlink(absl::StrCat(incoming_dir_, "/", id, ".json"))
        .IgnoreError();
  }
}

TEST_F(SpoolRunnerTest, KeepRefStopsAfterStageAnswered) {
  FakeOperations ops1;
  RunnerOptions opts1{.stop_after_stage = "answered"};
  Runner runner1(spool_dir_, ops1, opts1);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "keep_ref", "1", "feature", "name1"));

  EXPECT_THAT(runner1.RunOne(), StatusIs(absl::StatusCode::kAborted));
  EXPECT_TRUE(WorkExists(absl::StrCat(kId, ".json")));
  EXPECT_FALSE(AnswerExists(kId));

  // Fresh runner recovers: main has keep ref, completes cleanly without
  // re-fetch.
  FakeOperations ops2;
  ops2.main_has_keep_ref = true;
  Runner runner2(spool_dir_, ops2);
  ASSERT_THAT(runner2.Recover(), IsOk());

  EXPECT_THAT(ops2.calls, ElementsAre("MainHasKeepRef"));
  ASSERT_OK_AND_ASSIGN(std::string answer, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer, "granted"));
  EXPECT_FALSE(WorkExists(absl::StrCat(kId, ".json")));
  EXPECT_FALSE(IncomingExists(absl::StrCat(kId, ".json")));
}

TEST_F(SpoolRunnerTest,
       LoadWorkRecordWithOnlyStageMovesToBadDoesNotReadIncoming) {
  WriteWork(absl::StrCat(kId, ".json"),
            R"({"id":")" + std::string(kId) + R"(","stage":"taken"})");
  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));

  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  EXPECT_FALSE(runner.Recover().ok());
  EXPECT_FALSE(AnswerExists(kId));
  EXPECT_TRUE(WorkExists(absl::StrCat("bad-", kId)));
}

TEST_F(SpoolRunnerTest, LoadWorkRecordMissingStageMovesToBad) {
  WriteWork(absl::StrCat(kId, ".json"),
            R"({"id":")" + std::string(kId) + R"("})");

  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  EXPECT_FALSE(runner.Recover().ok());
  EXPECT_TRUE(WorkExists(absl::StrCat("bad-", kId)));
}

TEST_F(SpoolRunnerTest, LoadWorkRecordNonStringStageMovesToBad) {
  WriteWork(absl::StrCat(kId, ".json"),
            R"({"id":")" + std::string(kId) + R"(","stage":42})");

  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  EXPECT_FALSE(runner.Recover().ok());
  EXPECT_TRUE(WorkExists(absl::StrCat("bad-", kId)));
}

TEST_F(SpoolRunnerTest, LoadWorkRecordNonStringKindMovesToBad) {
  WriteWork(absl::StrCat(kId, ".json"), R"({"id":")" + std::string(kId) +
                                            R"(","stage":"taken","kind":42})");

  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  EXPECT_FALSE(runner.Recover().ok());
  EXPECT_TRUE(WorkExists(absl::StrCat("bad-", kId)));
}

TEST_F(SpoolRunnerTest, LoadWorkRecordUnknownKindInWorkReturnsError) {
  WriteWork(absl::StrCat(kId, ".json"),
            R"({"id":")" + std::string(kId) +
                R"(","stage":"taken","kind":"bogus","lane":"1","branch":"b"})");

  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  EXPECT_FALSE(runner.Recover().ok());
}

TEST_F(SpoolRunnerTest, RecoverKeepRefWithStageTakenRefusesWithoutKeepRef) {
  WriteWork(absl::StrCat(kId, ".json"),
            R"({"id":")" + std::string(kId) +
                R"(","stage":"taken","kind":"keep_ref","lane":"1",)"
                R"("branch":"b","name":"n1"})");

  FakeOperations ops;
  ops.main_has_keep_ref = false;
  ops.main_has_objects = true;
  Runner runner(spool_dir_, ops);
  ASSERT_THAT(runner.Recover(), IsOk());

  EXPECT_FALSE(absl::c_linear_search(ops.calls, "KeepRef"));
  EXPECT_THAT(ops.calls, IsEmpty());
  ASSERT_OK_AND_ASSIGN(std::string answer, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer, "refused"));
  EXPECT_TRUE(absl::StrContains(
      answer, "the runner restarted; main is unchanged; submit again"));
}

TEST_F(SpoolRunnerTest, RecoverMergeWithStageFetchedAndMainHasObjectsRefuses) {
  WriteWork(
      absl::StrCat(kId, ".json"),
      absl::StrCat(R"({"id":")", kId, R"(","stage":"fetched","commit":")",
                   kCommitSha, R"(","kind":"merge","lane":"1","branch":"b"})"));

  FakeOperations ops;
  ops.main_at_commit = false;
  ops.main_has_objects = true;
  Runner runner(spool_dir_, ops);
  ASSERT_THAT(runner.Recover(), IsOk());

  EXPECT_FALSE(absl::c_linear_search(ops.calls, "FastForwardMain"));
  ASSERT_OK_AND_ASSIGN(std::string answer, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer, "refused"));
  EXPECT_TRUE(absl::StrContains(
      answer, "the runner restarted; main is unchanged; submit again"));
}

TEST_F(SpoolRunnerTest, RecoverMergeWithStageFetchedAndNoObjectsRefuses) {
  WriteWork(
      absl::StrCat(kId, ".json"),
      absl::StrCat(R"({"id":")", kId, R"(","stage":"fetched","commit":")",
                   kCommitSha, R"(","kind":"merge","lane":"1","branch":"b"})"));

  FakeOperations ops;
  ops.main_at_commit = false;
  ops.main_has_objects = false;
  Runner runner(spool_dir_, ops);
  ASSERT_THAT(runner.Recover(), IsOk());

  ASSERT_OK_AND_ASSIGN(std::string answer, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer, "refused"));
  EXPECT_TRUE(absl::StrContains(
      answer, "the runner restarted; main is unchanged; submit again"));
}

TEST_F(SpoolRunnerTest, RecoverCheckWithStageTakenRefuses) {
  WriteWork(
      absl::StrCat(kId, ".json"),
      absl::StrCat(
          R"({"id":")", kId,
          R"(","stage":"taken","kind":"check","lane":"1","branch":"b"})"));

  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  ASSERT_THAT(runner.Recover(), IsOk());

  ASSERT_OK_AND_ASSIGN(std::string answer, ReadAnswer(kId));
  EXPECT_THAT(answer, HasSubstr("refused"));
  EXPECT_THAT(answer, HasSubstr("the runner restarted; ask again"));
}

TEST_F(SpoolRunnerTest, RecoverCheckWithStageCheckedRefuses) {
  WriteWork(
      absl::StrCat(kId, ".json"),
      absl::StrCat(
          R"({"id":")", kId,
          R"(","stage":"checked","kind":"check","lane":"1","branch":"b"})"));

  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  ASSERT_THAT(runner.Recover(), IsOk());

  ASSERT_OK_AND_ASSIGN(std::string answer, ReadAnswer(kId));
  EXPECT_THAT(answer, HasSubstr("refused"));
  EXPECT_THAT(answer, HasSubstr("the runner restarted; ask again"));
}

TEST_F(SpoolRunnerTest, RecoverMergeWithSha256CommitSucceeds) {
  WriteWork(
      absl::StrCat(kId, ".json"),
      absl::StrCat(R"({"id":")", kId, R"(","stage":"published","commit":")",
                   kSha256CommitSha,
                   R"(","kind":"merge","lane":"1","branch":"b"})"));

  FakeOperations ops;
  ops.main_has_objects = true;
  Runner runner(spool_dir_, ops);
  ASSERT_THAT(runner.Recover(), IsOk());

  ASSERT_OK_AND_ASSIGN(std::string answer, ReadAnswer(kId));
  EXPECT_THAT(answer, HasSubstr("granted"));
}

TEST_F(SpoolRunnerTest, RecoverSkipsDotAndBadFiles) {
  WriteWork(".hidden", "ignored");
  WriteWork("bad-old", "ignored");

  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  EXPECT_THAT(runner.Recover(), IsOk());
}

TEST_F(SpoolRunnerTest, RecoverAndRunPropagatesRecoverError) {
  WriteWork("corrupt.json", "corrupt");

  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  EXPECT_FALSE(runner.RecoverAndRun().ok());
}

TEST_F(SpoolRunnerTest, WorkRecordWithoutLaneOrBranchMovesToBad) {
  WriteWork(
      absl::StrCat(kId, ".json"),
      R"({"id":")" + std::string(kId) + R"(","stage":"taken","kind":"check"})");

  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  EXPECT_FALSE(runner.Recover().ok());
  EXPECT_FALSE(AnswerExists(kId));
  EXPECT_TRUE(WorkExists(absl::StrCat("bad-", kId)));
}

TEST_F(SpoolRunnerTest, LoadWorkRecordWithCorruptedIncomingMovesToBad) {
  WriteWork(absl::StrCat(kId, ".json"),
            R"({"id":")" + std::string(kId) + R"(","stage":"taken"})");
  WriteIncoming(absl::StrCat(kId, ".json"), "{invalid incoming json");

  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  EXPECT_FALSE(runner.Recover().ok());
  EXPECT_TRUE(WorkExists(absl::StrCat("bad-", kId)));
}

TEST_F(SpoolRunnerTest, IncomingFileWithoutJsonExtensionMovedToBad) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);

  WriteIncoming(kId, MakeRequestJson(kId, "check", "1", "feature"));

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  EXPECT_FALSE(AnswerExists(kId));
  EXPECT_FALSE(IncomingExists(kId));
  EXPECT_TRUE(WorkExists(absl::StrCat("bad-", kId)));
  EXPECT_THAT(ops.calls, IsEmpty());
}

TEST_F(SpoolRunnerTest, UnparseableRequestWithValidIdRefusesUnderStem) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"), "{not valid json");

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  ASSERT_OK_AND_ASSIGN(std::string answer, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer, "refused"));
  EXPECT_FALSE(IncomingExists(absl::StrCat(kId, ".json")));
}

TEST_F(SpoolRunnerTest, IdMismatchWithValidStemRefusesUnderStem) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kSecondId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  ASSERT_OK_AND_ASSIGN(std::string answer, ReadAnswer(kSecondId));
  EXPECT_TRUE(absl::StrContains(answer, "refused"));
  EXPECT_TRUE(absl::StrContains(answer, "id must be the file's stem"));
  EXPECT_FALSE(IncomingExists(absl::StrCat(kSecondId, ".json")));
}

TEST_F(SpoolRunnerTest, RecoverMergeWithStagePublishedAndNoObjectsRefuses) {
  WriteWork(
      absl::StrCat(kId, ".json"),
      absl::StrCat(R"({"id":")", kId, R"(","stage":"published","commit":")",
                   kCommitSha, R"(","kind":"merge","lane":"1","branch":"b"})"));

  FakeOperations ops;
  ops.main_at_commit = false;
  ops.main_has_objects = false;
  Runner runner(spool_dir_, ops);
  ASSERT_THAT(runner.Recover(), IsOk());

  EXPECT_FALSE(absl::c_linear_search(ops.calls, "FastForwardMain"));
  ASSERT_OK_AND_ASSIGN(std::string answer, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer, "refused"));
  EXPECT_TRUE(absl::StrContains(
      answer, "the runner restarted; main is unchanged; submit again"));
}

TEST_F(SpoolRunnerTest,
       RecoverMergeWithStagePublishedAndMainAtCommitGrantsWithoutFastForward) {
  WriteWork(
      absl::StrCat(kId, ".json"),
      absl::StrCat(R"({"id":")", kId, R"(","stage":"published","commit":")",
                   kCommitSha, R"(","kind":"merge","lane":"1","branch":"b"})"));

  FakeOperations ops;
  ops.main_at_commit = true;
  ops.main_has_objects = true;
  Runner runner(spool_dir_, ops);
  ASSERT_THAT(runner.Recover(), IsOk());

  EXPECT_FALSE(absl::c_linear_search(ops.calls, "FastForwardMain"));
  ASSERT_OK_AND_ASSIGN(std::string answer, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer, "granted"));
}

TEST_F(SpoolRunnerTest,
       PlantedIncomingFileWhenAnswerExistsRemovesIncomingWithoutRewriting) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);

  WriteAnswer(absl::StrCat(kId, ".json"),
              R"({"id":")" + std::string(kId) +
                  R"(","verdict":"refused","reason":"original verdict"})");

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  EXPECT_FALSE(IncomingExists(absl::StrCat(kId, ".json")));
  ASSERT_OK_AND_ASSIGN(std::string answer, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer, "original verdict"));
  EXPECT_FALSE(absl::StrContains(answer, "granted"));
  EXPECT_THAT(ops.calls, IsEmpty());
}

TEST_F(SpoolRunnerTest,
       CrashWindowAnswerWrittenBeforeIncomingUnlinkedCleansUpIncomingOnRunOne) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);

  WriteAnswer(absl::StrCat(kId, ".json"),
              R"({"id":")" + std::string(kId) +
                  R"(","verdict":"granted","output_tail":"done\n"})");
  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  EXPECT_FALSE(IncomingExists(absl::StrCat(kId, ".json")));
  ASSERT_OK_AND_ASSIGN(std::string answer, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer, "done"));
  EXPECT_THAT(ops.calls, IsEmpty());
}

TEST_F(SpoolRunnerTest, IncomingFifoMovedToBadAndQueueContinues) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  std::string fifo_path =
      absl::StrCat(incoming_dir_, "/0000000000000000000-1-1.json");
  ASSERT_THAT(backing::Mknodat(DirFd::Cwd(), fifo_path, S_IFIFO | kFileMode, 0),
              IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fifo_writer,
      syscalls::open(fifo_path, O_RDWR | O_NONBLOCK | O_CLOEXEC));
  ASSERT_THAT(backing::Write(fifo_writer, "hello\n", 6), IsOk());
  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  EXPECT_FALSE(IncomingExists("0000000000000000000-1-1.json"));
  EXPECT_TRUE(WorkExists("bad-0000000000000000000-1-1"));

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  EXPECT_TRUE(AnswerExists(kId));
  ASSERT_THAT(fifo_writer.Close(), IsOk());
}

TEST_F(SpoolRunnerTest, IncomingSymlinkMovedToBadAndQueueContinues) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  std::string target_path = absl::StrCat(spool_dir_, "/target.json");
  WriteFile(target_path, MakeRequestJson(kId, "check", "1", "feature"));
  std::string link_path =
      absl::StrCat(incoming_dir_, "/0000000000000000000-1-0.json");
  ASSERT_THAT(syscalls::symlink(target_path, link_path), IsOk());

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  EXPECT_FALSE(IncomingExists("0000000000000000000-1-0.json"));
  EXPECT_TRUE(WorkExists("bad-0000000000000000000-1-0"));
}

TEST_F(SpoolRunnerTest, IncomingOversizeFileAnswersRefusedAndQueueContinues) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  std::string big_content(kOversizeRequestBytes, ' ');
  WriteIncoming("0000000000000000000-1-0.json", big_content);
  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  EXPECT_FALSE(IncomingExists("0000000000000000000-1-0.json"));
  EXPECT_FALSE(WorkExists("bad-0000000000000000000-1-0"));
  EXPECT_TRUE(AnswerExists("0000000000000000000-1-0"));
  ASSERT_OK_AND_ASSIGN(std::string answer,
                       ReadAnswer("0000000000000000000-1-0"));
  EXPECT_TRUE(absl::StrContains(answer, "refused"));
  EXPECT_TRUE(
      absl::StrContains(answer, "the request text must be at most 4096 bytes"));

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  EXPECT_TRUE(AnswerExists(kId));
}

TEST_F(SpoolRunnerTest, IncomingLongNameMovedToBadWithoutEnametoolong) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  std::string long_name(kMaxFilenameBytes, 'a');
  WriteIncoming(long_name, "bad content");

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  EXPECT_FALSE(IncomingExists(long_name));
}

TEST_F(SpoolRunnerTest, ExistingBadDirectoryDoesNotWedgeQueue) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  ASSERT_THAT(
      syscalls::mkdir(absl::StrCat(work_dir_, "/bad-badentry"), kDirMode),
      IsOk());
  WriteIncoming("badentry", "not json");

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  EXPECT_FALSE(IncomingExists("badentry"));
}

TEST_F(SpoolRunnerTest, WorkDirectoryReplacedWithRegularFileFailsRecordStage) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  testonly::RemoveAll(work_dir_);
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      syscalls::open(work_dir_, O_WRONLY | O_CREAT | O_TRUNC, kFileMode));
  ASSERT_THAT(fd.Close(), IsOk());

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));
  EXPECT_FALSE(runner.RunOne().ok());
}

TEST_F(SpoolRunnerTest,
       AnswersDirectoryReplacedWithRegularFileFailsWriteAnswer) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  testonly::RemoveAll(answers_dir_);
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      syscalls::open(answers_dir_, O_WRONLY | O_CREAT | O_TRUNC, kFileMode));
  ASSERT_THAT(fd.Close(), IsOk());

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));
  EXPECT_FALSE(runner.RunOne().ok());
}

TEST_F(SpoolRunnerTest, MergeRecordsCommitInWorkRecord) {
  FakeOperations ops;
  RunnerOptions opts{.stop_after_stage = "fetched"};
  Runner runner(spool_dir_, ops, opts);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "merge", "1", "feature"));

  EXPECT_THAT(runner.RunOne(), StatusIs(absl::StatusCode::kAborted));
  ASSERT_OK_AND_ASSIGN(
      std::string work_contents,
      testonly::ReadFileToString(absl::StrCat(work_dir_, "/", kId, ".json")));
  EXPECT_TRUE(absl::StrContains(work_contents, R"("commit":)"));
}

TEST_F(SpoolRunnerTest,
       CrashRecoverAndRunOneWithUnsuffixedIncomingDoesNotDuplicateOrWedge) {
  FakeOperations ops1;
  RunnerOptions opts1{.stop_after_stage = "taken"};
  Runner runner1(spool_dir_, ops1, opts1);

  WriteIncoming("unsuffixed_request", MakeRequestJson(kId, "check", "1", "b"));
  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "b"));

  EXPECT_THAT(runner1.RunOne(), StatusIs(absl::StatusCode::kAborted));
  EXPECT_TRUE(WorkExists(absl::StrCat(kId, ".json")));

  FakeOperations ops2;
  Runner runner2(spool_dir_, ops2);
  ASSERT_THAT(runner2.Recover(), IsOk());
  EXPECT_TRUE(AnswerExists(kId));

  EXPECT_THAT(runner2.RunOne(), IsOkAndHolds(true));
  EXPECT_FALSE(IncomingExists("unsuffixed_request"));
  EXPECT_FALSE(AnswerExists("unsuffixed_request"));
}

TEST_F(SpoolRunnerTest,
       MergeLaneCheckRefusalReasonIsFixedSentenceAndOutputTailIsCapped) {
  FakeOperations ops;
  std::string dropped_prefix(kOversizeTailBytes - kMaxOutputTailBytes, 'x');
  std::string kept_suffix(kMaxOutputTailBytes, 'y');
  std::string long_tail = absl::StrCat(dropped_prefix, kept_suffix);
  ops.merge_lane_check_outcome = {.ok = false, .tail = long_tail};
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));

  ASSERT_OK_AND_ASSIGN(bool ran, runner.RunOne());
  EXPECT_TRUE(ran);

  ASSERT_OK_AND_ASSIGN(std::string answer_json, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer_json, R"("verdict":"refused")"));
  EXPECT_TRUE(absl::StrContains(answer_json,
                                R"("reason":"merge_lane --check failed")"));
  EXPECT_FALSE(absl::StrContains(answer_json, R"("reason":")" + long_tail));
  EXPECT_TRUE(absl::StrContains(
      answer_json, absl::StrCat(R"("output_tail":")", kept_suffix, R"(")")));
  EXPECT_FALSE(absl::StrContains(answer_json, "x"));
}

TEST_F(SpoolRunnerTest,
       PlantedIncomingDirectoryWhenAnswerExistsMovedToBadAndQueueContinues) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);

  std::string answered_id = "0000000000000000000-1-0";
  WriteAnswer(absl::StrCat(answered_id, ".json"),
              R"({"id":"0000000000000000000-1-0","verdict":"granted"})");
  ASSERT_THAT(
      syscalls::mkdir(absl::StrCat(incoming_dir_, "/", answered_id, ".json"),
                      kDirMode),
      IsOk());
  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  EXPECT_FALSE(IncomingExists(absl::StrCat(answered_id, ".json")));
  EXPECT_TRUE(WorkExists(absl::StrCat("bad-", answered_id)));

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  EXPECT_TRUE(AnswerExists(kId));
}

TEST_F(
    SpoolRunnerTest,
    IncomingNonEmptyDirectoryCollidingWithExistingBadEntryMovedAsideAndQueueContinues) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);

  WriteWork("bad-0000-badentry", "existing bad evidence");
  std::string incoming_bad_dir = absl::StrCat(incoming_dir_, "/0000-badentry");
  ASSERT_THAT(syscalls::mkdir(incoming_bad_dir, kDirMode), IsOk());
  WriteFile(absl::StrCat(incoming_bad_dir, "/nested"), "nested content");
  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  EXPECT_FALSE(IncomingExists("0000-badentry"));

  ASSERT_OK_AND_ASSIGN(std::string bad_evidence, ReadWork("bad-0000-badentry"));
  EXPECT_EQ(bad_evidence, "existing bad evidence");

  ASSERT_OK_AND_ASSIGN(std::vector<std::string> work_entries,
                       testonly::ListDirectory(work_dir_));
  std::string holder_name;
  for (const auto &name : work_entries) {
    if (name.starts_with("bad-0000-badentry-")) {
      holder_name = name;
      break;
    }
  }
  ASSERT_THAT(holder_name, ::testing::Not(::testing::IsEmpty()));
  std::string nested_path =
      absl::StrCat(work_dir_, "/", holder_name, "/entry/nested");
  ASSERT_OK_AND_ASSIGN(std::string nested_content,
                       testonly::ReadFileToString(nested_path));
  EXPECT_EQ(nested_content, "nested content");

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  EXPECT_TRUE(AnswerExists(kId));
}

TEST_F(SpoolRunnerTest,
       MoveAsideToBadFailureWhenWorkDirIsFileReturnsErrorFromRunOne) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);

  testonly::RemoveAll(work_dir_);
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor fd,
      syscalls::open(work_dir_, O_WRONLY | O_CREAT | O_TRUNC, kFileMode));
  ASSERT_THAT(fd.Close(), IsOk());

  std::string incoming_bad_dir = absl::StrCat(incoming_dir_, "/0000-badentry");
  ASSERT_THAT(syscalls::mkdir(incoming_bad_dir, kDirMode), IsOk());
  WriteFile(absl::StrCat(incoming_bad_dir, "/nested"), "nested content");

  EXPECT_FALSE(runner.RunOne().ok());
}

TEST_F(SpoolRunnerTest,
       WorkRecordStagesRequiringCommitWithoutValidCommitMoveToBad) {
  struct StageCase {
    std::string_view stage;
    std::string_view kind;
    std::string_view commit_field;
  };
  StageCase cases[] = {
      {.stage = "fetched", .kind = "merge", .commit_field = ""},
      {.stage = "published", .kind = "merge", .commit_field = ""},
      {.stage = "merged", .kind = "merge", .commit_field = ""},
      {.stage = "answered", .kind = "merge", .commit_field = ""},
      {.stage = "keep_fetched", .kind = "keep_ref", .commit_field = ""},
      {.stage = "published",
       .kind = "merge",
       .commit_field = R"(,"commit":"not-a-hex-sha")"},
      {.stage = "published",
       .kind = "merge",
       .commit_field = R"(,"commit":42)"},
      {.stage = "checked", .kind = "keep_ref", .commit_field = ""},
      {.stage = "keep_fetched",
       .kind = "merge",
       .commit_field =
           R"(,"commit":"c0ffee0123456789c0ffee0123456789c0ffee01")"},
      {.stage = "published",
       .kind = "merge",
       .commit_field = R"(,"commit":"c0ffee")"},
      {.stage = "fetched", .kind = "check", .commit_field = ""},
      {.stage = "published",
       .kind = "merge",
       .commit_field =
           R"(,"commit":"zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz")"},
      {.stage = "published",
       .kind = "merge",
       .commit_field =
           R"(,"commit":"zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz")"},
  };

  for (size_t i = 0; i < std::size(cases); ++i) {
    std::string case_id = absl::StrCat("1730000000000000000-9-", i);
    std::string extra_name =
        cases[i].kind == "keep_ref" ? R"(,"name":"n1")" : "";
    WriteWork(absl::StrCat(case_id, ".json"),
              absl::StrCat(R"({"id":")", case_id, R"(","stage":")",
                           cases[i].stage, R"(","kind":")", cases[i].kind,
                           R"(","lane":"1","branch":"b")", extra_name,
                           cases[i].commit_field, "}"));

    FakeOperations ops;
    ops.main_at_commit = true;
    ops.main_has_objects = true;
    ops.main_has_keep_ref = true;
    Runner runner(spool_dir_, ops);

    EXPECT_FALSE(runner.Recover().ok());
    EXPECT_THAT(ops.calls, IsEmpty());
    EXPECT_FALSE(AnswerExists(case_id));
    EXPECT_FALSE(WorkExists(absl::StrCat(case_id, ".json")));
    EXPECT_TRUE(WorkExists(absl::StrCat("bad-", case_id)));
  }
}

TEST_F(SpoolRunnerTest, MergeOutcomeWithEmptyCommitRefusesMainUntouched) {
  FakeOperations ops;
  ops.merge_lane_merge_outcome = {
      .ok = true, .tail = "merge ok\n", .commit = ""};
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "merge", "1", "feature"));

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  EXPECT_THAT(ops.calls,
              ElementsAre("LaneIsClone", "LaneHasBranch", "IsFastForward",
                          "MergeLaneCheck", "MergeLaneMerge"));
  ASSERT_OK_AND_ASSIGN(std::string answer, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer, R"("verdict":"refused")"));
}

TEST_F(SpoolRunnerTest, KeepFetchWithEmptyCommitRefusesMainUntouched) {
  FakeOperations ops;
  ops.keep_fetch_commit = "";
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "keep_ref", "1", "feature", "myref"));

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  EXPECT_THAT(ops.calls, ElementsAre("LaneIsClone", "LaneHasBranch",
                                     "MainHasBranch", "KeepFetch"));
  ASSERT_OK_AND_ASSIGN(std::string answer, ReadAnswer(kId));
  EXPECT_TRUE(absl::StrContains(answer, R"("verdict":"refused")"));
}

TEST_F(SpoolRunnerTest,
       IncomingLongNamesSharing64BytePrefixDoNotOverwriteInWorkBad) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);

  std::string prefix(kMaxBadStemBytes, 'a');
  std::string name1 = absl::StrCat(prefix, "-first");
  std::string name2 = absl::StrCat(prefix, "-second");
  WriteIncoming(name1, "first-evidence");
  WriteIncoming(name2, "second-evidence");

  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  EXPECT_THAT(runner.RunOne(), IsOkAndHolds(true));
  EXPECT_FALSE(IncomingExists(name1));
  EXPECT_FALSE(IncomingExists(name2));

  ASSERT_OK_AND_ASSIGN(std::vector<std::string> work_entries,
                       testonly::ListDirectory(work_dir_));
  ASSERT_EQ(work_entries.size(), 2u);
  EXPECT_TRUE(work_entries[0].starts_with(absl::StrCat("bad-", prefix, "-")));
  EXPECT_TRUE(work_entries[1].starts_with(absl::StrCat("bad-", prefix, "-")));
  EXPECT_NE(work_entries[0], work_entries[1]);
  ASSERT_OK_AND_ASSIGN(std::string content0,
                       testonly::ReadFileToString(
                           absl::StrCat(work_dir_, "/", work_entries[0])));
  ASSERT_OK_AND_ASSIGN(std::string content1,
                       testonly::ReadFileToString(
                           absl::StrCat(work_dir_, "/", work_entries[1])));
  EXPECT_THAT(
      std::vector<std::string>({content0, content1}),
      ::testing::UnorderedElementsAre("first-evidence", "second-evidence"));
}

TEST_F(SpoolRunnerTest, RecoverAndRunDrainsIncoming) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "b1"));
  WriteIncoming(absl::StrCat(kSecondId, ".json"),
                MakeRequestJson(kSecondId, "check", "1", "b2"));

  ASSERT_THAT(runner.RecoverAndRun(), IsOk());
  EXPECT_TRUE(AnswerExists(kId));
  EXPECT_TRUE(AnswerExists(kSecondId));
  EXPECT_FALSE(IncomingExists(absl::StrCat(kId, ".json")));
  EXPECT_FALSE(IncomingExists(absl::StrCat(kSecondId, ".json")));
}

TEST_F(SpoolRunnerTest, MoveAsideToBadPreRemovedSourceReturnsOk) {
  std::string nonexistent = absl::StrCat(incoming_dir_, "/does-not-exist");
  EXPECT_THAT(MoveAsideToBad(nonexistent, "entry", work_dir_), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> work_entries,
                       testonly::ListDirectory(work_dir_));
  EXPECT_THAT(work_entries, IsEmpty());
}

TEST_F(SpoolRunnerTest, HandleCheckRecordStageCheckedFailsWhenWorkDirIsFile) {
  FakeOperations ops;
  ops.on_merge_lane_check = [&] { ReplaceWorkDirWithFile(); };
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));
  EXPECT_THAT(runner.RunOne(), ::testing::Not(IsOk()));
}

TEST_F(SpoolRunnerTest, HandleMergeRecordStageCheckedFailsWhenWorkDirIsFile) {
  FakeOperations ops;
  ops.on_merge_lane_check = [&] { ReplaceWorkDirWithFile(); };
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "merge", "1", "feature"));
  EXPECT_THAT(runner.RunOne(), ::testing::Not(IsOk()));
}

TEST_F(SpoolRunnerTest, HandleMergeRecordStageFetchedFailsWhenWorkDirIsFile) {
  FakeOperations ops;
  ops.on_merge_lane_merge = [&] { ReplaceWorkDirWithFile(); };
  RunnerOptions opts{.stop_after_stage = "fetched"};
  Runner runner(spool_dir_, ops, opts);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "merge", "1", "feature"));
  EXPECT_THAT(runner.RunOne(), ::testing::Not(IsOk()));
}

// A record of the stage after `stop_stage` is two bytes longer than the one of
// `stop_stage` ("fetched" to "published", "merged" to "answered"): a file size
// limit of the stopped record's size lets every record up to it be written and
// fails the next one (RLIMIT_FSIZE, setrlimit(2); SIGXFSZ is ignored so that
// the write returns EFBIG, signal(7)).
TEST_F(SpoolRunnerTest, HandleMergeRecordStagePublishedFailsPastTheSizeLimit) {
  {
    FakeOperations ops;
    RunnerOptions opts{.stop_after_stage = "fetched"};
    Runner runner(spool_dir_, ops, opts);
    WriteIncoming(absl::StrCat(kId, ".json"),
                  MakeRequestJson(kId, "merge", "1", "feature"));
    ASSERT_THAT(runner.RunOne(), ::testing::Not(IsOk()));
  }
  ASSERT_OK_AND_ASSIGN(off_t fetched_size, testonly::FileSize(absl::StrCat(
                                               work_dir_, "/", kId, ".json")));
  FailWritesPastTheSizeLimit limit(static_cast<rlim_t>(fetched_size));
  ASSERT_THAT(limit.status(), IsOk());

  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  EXPECT_THAT(runner.RunOne(), ::testing::Not(IsOk()));
  EXPECT_FALSE(AnswerExists(kId));
}

TEST_F(SpoolRunnerTest, HandleMergeRecordStageMergedFailsWhenWorkDirIsFile) {
  FakeOperations ops;
  ops.on_fast_forward_main = [&] { ReplaceWorkDirWithFile(); };
  RunnerOptions opts{.stop_after_stage = "merged"};
  Runner runner(spool_dir_, ops, opts);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "merge", "1", "feature"));
  EXPECT_THAT(runner.RunOne(), ::testing::Not(IsOk()));
}

TEST_F(SpoolRunnerTest, HandleMergeRecordStageAnsweredFailsWhenWorkDirIsFile) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  runner.SetAfterStageRecorded([this](std::string_view stage) {
    if (stage == "merged") {
      ReplaceWorkDirWithFile();
    }
  });

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "merge", "1", "feature"));
  EXPECT_THAT(runner.RunOne(), ::testing::Not(IsOk()));
  EXPECT_FALSE(AnswerExists(kId));
}

TEST_F(SpoolRunnerTest,
       HandleKeepRefRecordStageKeepFetchedFailsWhenWorkDirIsFile) {
  FakeOperations ops;
  ops.on_keep_fetch = [&] { ReplaceWorkDirWithFile(); };
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "keep_ref", "1", "feature", "name1"));
  EXPECT_THAT(runner.RunOne(), ::testing::Not(IsOk()));
}

TEST_F(SpoolRunnerTest,
       HandleKeepRefRecordStageAnsweredFailsWhenWorkDirIsFile) {
  FakeOperations ops;
  ops.on_keep_ref = [&] { ReplaceWorkDirWithFile(); };
  Runner runner(spool_dir_, ops);

  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "keep_ref", "1", "feature", "name1"));
  EXPECT_THAT(runner.RunOne(), ::testing::Not(IsOk()));
}

TEST_F(SpoolRunnerTest,
       RecoverMergeRecordStageMergedAtCommitFailsWhenWorkDirIsFile) {
  FakeOperations ops;
  ops.main_at_commit = true;
  ops.on_main_at_commit = [&] { ReplaceWorkDirWithFile(); };
  Runner runner(spool_dir_, ops);

  WriteWork(
      absl::StrCat(kId, ".json"),
      absl::StrCat(R"({"id":")", kId, R"(","stage":"published","commit":")",
                   kCommitSha, R"(","kind":"merge","lane":"1","branch":"b"})"));
  EXPECT_THAT(runner.Recover(), ::testing::Not(IsOk()));
}

TEST_F(SpoolRunnerTest,
       RecoverMergeRecordStageMergedPublishedFailsWhenWorkDirIsFile) {
  FakeOperations ops;
  ops.main_at_commit = false;
  ops.main_has_objects = true;
  ops.on_fast_forward_main = [&] { ReplaceWorkDirWithFile(); };
  Runner runner(spool_dir_, ops);

  WriteWork(
      absl::StrCat(kId, ".json"),
      absl::StrCat(R"({"id":")", kId, R"(","stage":"published","commit":")",
                   kCommitSha, R"(","kind":"merge","lane":"1","branch":"b"})"));
  EXPECT_THAT(runner.Recover(), ::testing::Not(IsOk()));
}

// One runner per spool (section 8a): the lock is a flock(2) on spool.lock, so
// a second open of it is refused while the first is held, and free again once
// it is closed (or its holder died).
TEST_F(SpoolRunnerTest, TheSpoolLockRefusesASecondRunner) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor first, LockSpool(spool_dir_));
  EXPECT_THAT(LockSpool(spool_dir_),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("another runner holds")));
  ASSERT_THAT(first.Close(), IsOk());
  EXPECT_THAT(LockSpool(spool_dir_), IsOk());
}

TEST_F(SpoolRunnerTest, TheSpoolLockNeedsTheSpoolDirectory) {
  EXPECT_THAT(LockSpool(absl::StrCat(spool_dir_, "/absent")),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(SpoolRunnerTest, TheWaitReturnsAtOnceWhenARequestIsWaiting) {
  WriteIncoming(".tmp-1", "partial");
  WriteIncoming(absl::StrCat(kId, ".json"), "{}");
  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  std::vector<std::string> reads;
  EXPECT_THAT(runner.WaitForRequest(
                  {.before_read = [&] { reads.emplace_back("read"); }}),
              IsOk());
  EXPECT_THAT(reads, IsEmpty());
}

// The client writes .tmp-ID and renames it to ID.json (section 5.3): the
// creation of the temporary file wakes the wait, which goes on waiting; the
// rename ends it. Each step is taken just before the wait blocks, so both
// events arrive while it watches.
TEST_F(SpoolRunnerTest, TheWaitSleepsThroughATempFileAndWakesOnItsRename) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  std::string temp = absl::StrCat(incoming_dir_, "/.tmp-", kId);
  std::string request = absl::StrCat(incoming_dir_, "/", kId, ".json");
  std::vector<std::string> steps;
  auto before_read = [&] {
    if (steps.empty()) {
      WriteFile(temp, MakeRequestJson(kId, "check", "1", "feature"));
      steps.emplace_back("wrote the temporary file");
    } else {
      steps.emplace_back(syscalls::rename(temp, request).ok() ? "renamed"
                                                              : "no rename");
    }
  };
  EXPECT_THAT(runner.WaitForRequest({.before_read = before_read}), IsOk());
  EXPECT_THAT(steps, ElementsAre("wrote the temporary file", "renamed"));
}

// A request that arrives right after incoming/ was listed, before the wait
// blocks, wakes it: the watch was set before the listing. A watch set after
// the listing would miss it, and the wait would sleep for ever.
TEST_F(SpoolRunnerTest, TheWaitWakesForARequestRightAfterTheListing) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  std::vector<std::string> listings;
  auto after_listing = [&] {
    if (listings.empty()) {
      WriteIncoming(absl::StrCat(kId, ".json"), "{}");
    }
    listings.emplace_back("listed");
  };
  EXPECT_THAT(runner.WaitForRequest({.after_listing = after_listing}), IsOk());
  EXPECT_THAT(listings, ElementsAre("listed", "listed"));
}

TEST_F(SpoolRunnerTest, TheWaitFailsWithoutIncoming) {
  testonly::RemoveAll(incoming_dir_);
  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  EXPECT_THAT(runner.WaitForRequest(), StatusIs(absl::StatusCode::kNotFound));
}

// incoming/ removed while the wait watches it: inotify(7) reports IN_IGNORED
// for a watch the kernel removed, which wakes the wait, and the listing that
// follows fails.
TEST_F(SpoolRunnerTest, TheWaitFailsWhenIncomingGoesWhileItWaits) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  EXPECT_THAT(runner.WaitForRequest(
                  {.before_read = [&] { testonly::RemoveAll(incoming_dir_); }}),
              StatusIs(absl::StatusCode::kNotFound));
}

// incoming/ renamed away while the wait watches it: the watch follows the
// directory, not its name, so the wait would sleep on the old directory for
// ever. IN_MOVE_SELF ("Watched file/directory was itself moved", inotify(7))
// fails it. The temporary file written into the moved directory wakes a wait
// that ignores the move, so that it fails rather than hangs.
TEST_F(SpoolRunnerTest, TheWaitFailsWhenIncomingIsMovedAway) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  std::string moved = absl::StrCat(spool_dir_, "/moved");
  EXPECT_THAT(runner.WaitForRequest(
                  {.before_read =
                       [&] {
                         ASSERT_THAT(syscalls::rename(incoming_dir_, moved),
                                     IsOk());
                         WriteFile(absl::StrCat(moved, "/.tmp-1"), "partial");
                       }}),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("incoming/ was moved")));
}

// Serve answers what waits, then waits for each new request and answers it;
// it stops when it is told to (a test) or on an error.
TEST_F(SpoolRunnerTest, ServeAnswersWhatWaitsThenEachNewRequest) {
  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "check", "1", "feature"));
  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  std::vector<std::string> rounds;
  auto keep_serving = [&] {
    if (!rounds.empty()) return false;
    rounds.emplace_back(AnswerExists(kId) ? "first answered" : "unanswered");
    WriteIncoming(absl::StrCat(kSecondId, ".json"),
                  MakeRequestJson(kSecondId, "check", "1", "feature"));
    return true;
  };
  EXPECT_THAT(runner.Serve(keep_serving), IsOk());
  EXPECT_THAT(rounds, ElementsAre("first answered"));
  EXPECT_TRUE(AnswerExists(kSecondId));
}

TEST_F(SpoolRunnerTest, ServeStopsAtAnUnreadableWorkRecord) {
  WriteWork(absl::StrCat(kId, ".json"), "not json");
  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  std::vector<std::string> rounds;
  auto keep_serving = [&] {
    rounds.emplace_back("asked");
    return true;
  };
  EXPECT_THAT(runner.Serve(keep_serving),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(rounds, IsEmpty());
}

// Fail-stop (section 8a): a fast-forward that fails stops the queue; the next
// request waits in incoming/ for a human.
TEST_F(SpoolRunnerTest, ServeStopsAtAFailedFastForward) {
  WriteIncoming(absl::StrCat(kId, ".json"),
                MakeRequestJson(kId, "merge", "1", "feature"));
  WriteIncoming(absl::StrCat(kSecondId, ".json"),
                MakeRequestJson(kSecondId, "check", "1", "feature"));
  FakeOperations ops;
  ops.fast_forward_main_status = absl::FailedPreconditionError("main dirty");
  Runner runner(spool_dir_, ops);
  EXPECT_THAT(runner.Serve([] { return true; }),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_FALSE(AnswerExists(kId));
  EXPECT_TRUE(IncomingExists(absl::StrCat(kSecondId, ".json")));
}

TEST_F(SpoolRunnerTest, ServeStopsWhenTheWaitFails) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  auto keep_serving = [&] {
    testonly::RemoveAll(incoming_dir_);
    return true;
  };
  EXPECT_THAT(runner.Serve(keep_serving),
              StatusIs(absl::StatusCode::kNotFound));
}

// No descriptor left for the inotify instance: the wait fails with EMFILE
// (inotify_init1(2)). A limit of 0 lets no new descriptor be opened
// (setrlimit(2), RLIMIT_NOFILE: "one greater than the maximum file descriptor
// number that can be opened").
TEST_F(SpoolRunnerTest, TheWaitFailsWithoutADescriptorForItsWatch) {
  FakeOperations ops;
  Runner runner(spool_dir_, ops);
  absl::Status waited;
  {
    LimitOpenFiles limit(0);
    ASSERT_THAT(limit.status(), IsOk());
    waited = runner.WaitForRequest();
  }
  EXPECT_THAT(waited, StatusIs(absl::StatusCode::kResourceExhausted));
}

// A request that arrives while Serve waits, and fails (fail-stop), stops it.
TEST_F(SpoolRunnerTest, ServeStopsAtARequestThatFailsAfterAWait) {
  FakeOperations ops;
  ops.fast_forward_main_status = absl::FailedPreconditionError("main dirty");
  Runner runner(spool_dir_, ops);
  std::vector<std::string> rounds;
  auto keep_serving = [&] {
    rounds.emplace_back("asked");
    WriteIncoming(absl::StrCat(kId, ".json"),
                  MakeRequestJson(kId, "merge", "1", "feature"));
    return true;
  };
  EXPECT_THAT(runner.Serve(keep_serving),
              StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_THAT(rounds, ElementsAre("asked"));
  EXPECT_FALSE(AnswerExists(kId));
}

}  // namespace
}  // namespace dcfs::spool
