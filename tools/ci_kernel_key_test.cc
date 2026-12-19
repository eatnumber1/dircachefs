// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The key of the kernel cache (tools/ci_kernel_key.h) over a fake Bazel and a
// fake git: it holds the same for the same inputs, changes with each class of
// input, and is refused when a query fails or lists nothing.
#include "tools/ci_kernel_key.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Contains;
using ::testing::HasSubstr;
using ::testing::Ne;
using ::testing::Not;

// What the checkout of a test holds, by path.
const std::vector<std::pair<std::string, std::string>> kFiles = {
    {"a/b", "alpha"},
    {"c.txt", "gamma"},
    {"MODULE.bazel", "m"},
    {"MODULE.bazel.lock", "l"},
    {".bazelversion", "v"},
    {"third_party/llvm/x", "x"},
    {"third_party/debian/y.lock", "y"},
};

// The key of the checkout above, answers below, no flags: sha256sum of the
// lines the header describes (action keys; each source file's digest and path;
// the named files'; git's), made with Python's hashlib.
constexpr std::string_view kGolden =
    "6098853b2785fd793ab57a4f43dedd102260204ba24f0222f0ca0eda33a0c0e3";

// Where Bazel's command is in the argv: python3 -I GATE bazel COMMAND.
constexpr size_t kBazelCommand = 4;

// A Bazel and a git that answer from a table, by the command they are asked
// (the fifth word of Bazel's argv, or `git`), and remember what they were
// asked.
class FakeHost : public KernelKeyHost {
 public:
  std::string aquery =
      R"({"actions":[{"actionKey":"bbb"},{"actionKey":"aaa"}]})";
  std::string query = "//a:b\n//:c.txt\n@@external//:z\n";
  std::string git = "third_party/llvm/x\nthird_party/debian/y.lock\n";
  bool aquery_fails = false;
  bool query_fails = false;
  bool git_fails = false;
  bool sha256_fails = false;
  std::vector<std::vector<std::string>> asked;

  absl::StatusOr<std::string> Stdout(
      std::span<const std::string> argv) override {
    asked.emplace_back(argv.begin(), argv.end());
    const std::string &command =
        argv[0] == "git" ? argv[0] : argv[kBazelCommand];
    if (command == "git") return Answer(git, git_fails);
    if (command == "aquery") return Answer(aquery, aquery_fails);
    if (command == "query") return Answer(query, query_fails);
    return absl::InternalError(absl::StrCat("unexpected ", command));
  }

  // The declared busybox's sha256sum applet, not a tool of the executor.
  explicit FakeHost(std::string busybox) : busybox_(std::move(busybox)) {}

  absl::StatusOr<std::string> Sha256(std::string_view bytes) override {
    if (sha256_fails) return absl::InternalError("sha256sum failed");
    return RunSha256sum(busybox_, bytes);
  }

 private:
  std::string busybox_;

  static absl::StatusOr<std::string> Answer(const std::string &text,
                                            bool fails) {
    if (fails) return absl::InternalError("exit 1");
    return text;
  }
};

class CiKernelKeyTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(workspace_, ScriptNewDirectory("checkout"));
    for (const auto &[path, contents] : kFiles) Write(path, contents);
    request_.workspace = workspace_;
    request_.targets = {"//third_party/linux:a", "//third_party/linux:b"};
  }

  void Write(std::string_view path, std::string_view contents) {
    ASSERT_THAT(ScriptWriteFile(absl::StrCat(workspace_, "/", path), contents),
                IsOk());
  }

  absl::StatusOr<std::string> Key() { return KernelKey(request_, host_); }

  // The key now, which must be present.
  std::string KeyNow() {
    absl::StatusOr<std::string> key = Key();
    EXPECT_THAT(key, IsOk());
    return key.ok() ? *key : "";
  }

  std::string workspace_;
  KernelKeyRequest request_;
  // The declared busybox (//test/env:busybox), whose sha256sum applet hashes.
  std::string busybox_ = ScriptPathFromEnv("BUSYBOX");
  FakeHost host_{busybox_};
};

TEST_F(CiKernelKeyTest, Sha256sumGivesTheDigestsOfTheStandard) {
  EXPECT_THAT(RunSha256sum(busybox_, "abc"),
              IsOkAndHolds("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb41"
                           "0ff61f20015ad"));
  EXPECT_THAT(RunSha256sum(busybox_, ""),
              IsOkAndHolds("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca49"
                           "5991b7852b855"));
}

TEST_F(CiKernelKeyTest, ASha256sumThatIsNotThereIsRefused) {
  EXPECT_THAT(RunSha256sum("/nonexistent", "abc"), Not(IsOk()));
}

TEST_F(CiKernelKeyTest, TheKeyOfAKnownCheckoutIsTheGoldenOne) {
  EXPECT_EQ(KeyNow(), kGolden);
}

TEST_F(CiKernelKeyTest, TheSameInputsGiveTheSameKey) {
  EXPECT_EQ(KeyNow(), KeyNow());
}

TEST_F(CiKernelKeyTest, TheOrderBazelListsActionsAndFilesInDoesNotMatter) {
  std::string key = KeyNow();
  host_.aquery = R"({"actions":[{"actionKey":"aaa"},{"actionKey":"bbb"}]})";
  host_.query = "//:c.txt\n//a:b\n";
  EXPECT_EQ(KeyNow(), key);
}

TEST_F(CiKernelKeyTest, AnActionKeyChangesTheKey) {
  std::string key = KeyNow();
  host_.aquery = R"({"actions":[{"actionKey":"bbb"},{"actionKey":"aac"}]})";
  EXPECT_THAT(KeyNow(), Ne(key));
}

TEST_F(CiKernelKeyTest, AnAddedActionChangesTheKey) {
  std::string key = KeyNow();
  host_.aquery =
      R"({"actions":[{"actionKey":"bbb"},{"actionKey":"aaa"},{"actionKey":"c"}]})";
  EXPECT_THAT(KeyNow(), Ne(key));
}

TEST_F(CiKernelKeyTest, ASourceFilesContentsChangeTheKey) {
  std::string key = KeyNow();
  Write("a/b", "alphA");
  EXPECT_THAT(KeyNow(), Ne(key));
}

TEST_F(CiKernelKeyTest, AnotherListedSourceFileChangesTheKey) {
  std::string key = KeyNow();
  Write("d.txt", "delta");
  host_.query = absl::StrCat(host_.query, "//:d.txt\n");
  EXPECT_THAT(KeyNow(), Ne(key));
}

TEST_F(CiKernelKeyTest, EachNamedFilesContentsChangeTheKey) {
  std::string key = KeyNow();
  for (std::string_view path :
       {"MODULE.bazel", "MODULE.bazel.lock", ".bazelversion"}) {
    Write(path, "changed");
    EXPECT_THAT(KeyNow(), Ne(key)) << path;
    Write(path, [&] {
      for (const auto &[name, contents] : kFiles) {
        if (name == path) return contents;
      }
      return std::string();
    }());
    EXPECT_EQ(KeyNow(), key) << path << " restored";
  }
}

TEST_F(CiKernelKeyTest, EachFileGitListsChangesTheKey) {
  std::string key = KeyNow();
  for (std::string_view path :
       {"third_party/llvm/x", "third_party/debian/y.lock"}) {
    Write(path, "changed");
    EXPECT_THAT(KeyNow(), Ne(key)) << path;
    Write(path, path == "third_party/llvm/x" ? "x" : "y");
  }
}

TEST_F(CiKernelKeyTest, AnotherFileGitListsChangesTheKey) {
  std::string key = KeyNow();
  Write("third_party/llvm/z", "z");
  host_.git = absl::StrCat(host_.git, "third_party/llvm/z\n");
  EXPECT_THAT(KeyNow(), Ne(key));
}

TEST_F(CiKernelKeyTest, TheFlagsGoToAqueryAndTheTargetsToBoth) {
  request_.flags = {"--config=asan"};
  KeyNow();
  ASSERT_EQ(host_.asked.size(), 3u);
  for (const std::vector<std::string> &argv : host_.asked) {
    if (argv[0] == "git") continue;
    EXPECT_THAT(
        argv.back(),
        HasSubstr("deps(//third_party/linux:a + //third_party/linux:b)"))
        << "the kernels' dependencies";
    // Bazel's query refuses the build's configs (and its answer is the same
    // under any).
    if (argv[kBazelCommand] == "aquery") {
      EXPECT_THAT(argv, Contains("--config=asan"));
      EXPECT_THAT(argv, Contains("--output=jsonproto"));
    } else {
      EXPECT_THAT(argv, Not(Contains("--config=asan")));
    }
  }
}

TEST_F(CiKernelKeyTest, TheFlagsChangeWhatAquerySaysAndSoTheKey) {
  std::string key = KeyNow();
  request_.flags = {"--config=asan"};
  host_.aquery = R"({"actions":[{"actionKey":"bbb"},{"actionKey":"asan"}]})";
  EXPECT_THAT(KeyNow(), Ne(key));
}

TEST_F(CiKernelKeyTest, AFailedAqueryIsRefused) {
  host_.aquery_fails = true;
  EXPECT_THAT(Key(), StatusIs(absl::StatusCode::kInternal));
}

TEST_F(CiKernelKeyTest, AFailedQueryIsRefused) {
  host_.query_fails = true;
  EXPECT_THAT(Key(), StatusIs(absl::StatusCode::kInternal));
}

TEST_F(CiKernelKeyTest, AFailedGitIsRefused) {
  host_.git_fails = true;
  EXPECT_THAT(Key(), StatusIs(absl::StatusCode::kInternal));
}

TEST_F(CiKernelKeyTest, AnEmptySourceListIsRefused) {
  host_.query = "";
  EXPECT_THAT(Key(), StatusIs(absl::StatusCode::kInternal,
                              HasSubstr("no source file")));
}

TEST_F(CiKernelKeyTest, ASourceListOfExternalRepositoriesAloneIsRefused) {
  host_.query = "@@external//:z\n";
  EXPECT_THAT(Key(), StatusIs(absl::StatusCode::kInternal,
                              HasSubstr("no source file")));
}

TEST_F(CiKernelKeyTest, NoActionIsRefused) {
  host_.aquery = R"({"actions":[]})";
  EXPECT_THAT(Key(),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("no action")));
}

TEST_F(CiKernelKeyTest, AqueryThatPrintsNoJsonIsRefused) {
  host_.aquery = "INFO: not json";
  EXPECT_THAT(Key(),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("no JSON")));
}

TEST_F(CiKernelKeyTest, ASourceFileThatCannotBeReadIsRefused) {
  host_.query = absl::StrCat(host_.query, "//:missing.txt\n");
  EXPECT_THAT(Key(), Not(IsOk()));
}

TEST_F(CiKernelKeyTest, AnAqueryWithNoActionsMemberIsRefused) {
  host_.aquery = R"({"other":[]})";
  EXPECT_THAT(Key(),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("no `actions`")));
}

TEST_F(CiKernelKeyTest, AnActionWithNoKeyIsRefused) {
  host_.aquery = R"({"actions":[{"mnemonic":"Genrule"}]})";
  EXPECT_THAT(Key(),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("no actionKey")));
}

TEST_F(CiKernelKeyTest, ANamedFileThatIsMissingIsRefused) {
  ASSERT_THAT(syscalls::unlink(absl::StrCat(workspace_, "/MODULE.bazel.lock")),
              IsOk());
  EXPECT_THAT(Key(), Not(IsOk()));
}

TEST_F(CiKernelKeyTest, AFileGitListsThatIsMissingIsRefused) {
  host_.git = absl::StrCat(host_.git, "third_party/llvm/deleted\n");
  EXPECT_THAT(Key(), Not(IsOk()));
}

TEST_F(CiKernelKeyTest, ADigestThatFailsIsRefused) {
  host_.sha256_fails = true;
  EXPECT_THAT(Key(), StatusIs(absl::StatusCode::kInternal,
                              HasSubstr("sha256sum failed")));
}

TEST_F(CiKernelKeyTest, NoTargetIsRefused) {
  request_.targets.clear();
  EXPECT_THAT(Key(), StatusIs(absl::StatusCode::kInvalidArgument));
}

// A script that runs under the declared busybox and writes `body`.
class Sha256sumProgramTest : public CiKernelKeyTest {
 protected:
  std::string Script(std::string_view body) {
    std::string path = absl::StrCat(workspace_, "/fake_sha256sum");
    EXPECT_THAT(ScriptWriteFile(
                    path, absl::StrCat("#!", busybox_, " sh\n", body, "\n")),
                IsOk());
    EXPECT_THAT(syscalls::chmod(path, 0755), IsOk());
    return path;
  }
};

TEST_F(Sha256sumProgramTest, AProgramThatExitsNonZeroIsRefused) {
  EXPECT_THAT(
      RunSha256sum(Script("cat >/dev/null; exit 3"), "abc"),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("sha256sum failed")));
}

TEST_F(Sha256sumProgramTest, AProgramThatPrintsTooLittleIsRefused) {
  EXPECT_THAT(
      RunSha256sum(Script("cat >/dev/null; printf ab"), "abc"),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("sha256sum failed")));
}

// The command's request, from its arguments and its environment.
using Environment = absl::flat_hash_map<std::string, std::string>;

TEST(KernelKeyRequestTest, TheRequestIsTheArgumentsAndTheTwoVariables) {
  Environment environment = {
      {"BUILD_WORKSPACE_DIRECTORY", "/checkout"},
      {"DCFS_KERNEL_TARGETS", "//a:b  //c:d //e:f"},
  };
  std::vector<std::string> flags = {"--config=asan"};
  absl::StatusOr<KernelKeyRequest> request =
      KernelKeyRequestFrom(flags, environment);
  ASSERT_THAT(request, IsOk());
  EXPECT_EQ(request->workspace, "/checkout");
  EXPECT_THAT(request->flags, testing::ElementsAre("--config=asan"));
  EXPECT_THAT(request->targets,
              testing::ElementsAre("//a:b", "//c:d", "//e:f"));
}

TEST(KernelKeyRequestTest, ARequestWithNoWorkspaceIsRefused) {
  Environment environment = {{"DCFS_KERNEL_TARGETS", "//a:b"}};
  EXPECT_THAT(KernelKeyRequestFrom({}, environment),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("BUILD_WORKSPACE_DIRECTORY")));
}

TEST(KernelKeyRequestTest, ARequestWithNoTargetsIsRefused) {
  Environment environment = {{"BUILD_WORKSPACE_DIRECTORY", "/checkout"}};
  EXPECT_THAT(KernelKeyRequestFrom({}, environment),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("DCFS_KERNEL_TARGETS")));
  environment["DCFS_KERNEL_TARGETS"] = "  ";
  EXPECT_THAT(KernelKeyRequestFrom({}, environment),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

// The command's host runs programs of its PATH in the checkout: here a
// directory of the declared busybox's applets.
TEST_F(CiKernelKeyTest, TheProcessHostRunsProgramsOfItsPathInTheCheckout) {
  std::string bin = absl::StrCat(workspace_, "/bin");
  ASSERT_THAT(syscalls::mkdir(bin, 0755), IsOk());
  for (std::string_view applet : {"echo", "false", "pwd", "sha256sum"}) {
    ASSERT_THAT(syscalls::symlink(busybox_, absl::StrCat(bin, "/", applet)),
                IsOk());
  }
  ProcessKernelKeyHost host(bin, workspace_);
  EXPECT_THAT(host.Stdout({{"echo", "hi"}}), IsOkAndHolds("hi\n"));
  EXPECT_THAT(host.Stdout({{"pwd"}}),
              IsOkAndHolds(absl::StrCat(workspace_, "\n")));
  EXPECT_THAT(host.Stdout({{"false"}}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("failed")));
  EXPECT_THAT(host.Stdout({{"not-a-program"}}), Not(IsOk()));
  EXPECT_THAT(host.Sha256("abc"),
              IsOkAndHolds("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb41"
                           "0ff61f20015ad"));
  ProcessKernelKeyHost no_path("/nonexistent", workspace_);
  EXPECT_THAT(no_path.Sha256("abc"), Not(IsOk()));
}

}  // namespace
}  // namespace dcfs
