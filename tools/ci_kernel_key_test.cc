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

#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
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
using CheckoutFiles = std::vector<std::pair<std::string, std::string>>;
const CheckoutFiles &Files() {
  static const absl::NoDestructor<CheckoutFiles> kFiles(CheckoutFiles{
      {"a/b", "alpha"},
      {"c.txt", "gamma"},
      {"MODULE.bazel", "m"},
      {"MODULE.bazel.lock", "l"},
      {".bazelversion", "v"},
      {"third_party/llvm/x", "x"},
      {"third_party/debian/y.lock", "y"},
  });
  return *kFiles;
}

// The key of the checkout above, answers below, no flags: sha256sum of the
// lines the header describes (action keys; each source file's digest and path;
// the named file's; the repository definitions'; git's), made with Python's
// hashlib.
constexpr std::string_view kGolden =
    "dd6a06f25ed1e61c6635f90750a766055104e9356a5a7f84eae094a6e358abd1";

// Where Bazel's command is in the argv: tools/bazel COMMAND.
constexpr size_t kBazelCommand = 1;

// A Bazel and a git that answer from a table, by the command they are asked
// (the second word of Bazel's argv, or `git`), and remember what they were
// asked.
class FakeHost : public KernelKeyHost {
 public:
  std::string aquery =
      R"({"actions":[{"actionKey":"bbb"},{"actionKey":"aaa"}]})";
  std::string query = "//a:b\n//:c.txt\n@@external//:z\n";
  // The labels `bazel query` lists of the external repositories (the kernels'
  // dependencies and the files that define them).
  std::string external_query =
      "@absl//absl/base:x\n@@gloop+//:y\n@absl//absl:rules.bzl\n";
  // What `bazel mod show_repo REPO` prints, by the repository's name; a name
  // that is not here is an error, as Bazel's.
  absl::btree_map<std::string, std::string> definitions = {
      {"@absl", "http_archive(absl 1)"},
      {"@@gloop+", "http_archive(gloop 1)"},
      // A repository the kernels do not depend on: never asked about.
      {"@unused", "http_archive(unused 1)"},
  };
  std::string git = "third_party/llvm/x\n";
  bool aquery_fails = false;
  bool query_fails = false;
  bool external_query_fails = false;
  bool mod_fails = false;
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
    if (command == "query") {
      return absl::StrContains(argv.back(), "buildfiles")
                 ? Answer(external_query, external_query_fails)
                 : Answer(query, query_fails);
    }
    if (command == "mod") return ShowRepo(argv);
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

  // `mod show_repo REPO...`: each repository's definition under its header.
  absl::StatusOr<std::string> ShowRepo(std::span<const std::string> argv) {
    if (mod_fails || argv[kBazelCommand + 1] != "show_repo") {
      return absl::InternalError("exit 1");
    }
    std::string text;
    for (size_t i = kBazelCommand + 2; i < argv.size(); ++i) {
      auto found = definitions.find(argv[i]);
      if (found == definitions.end()) {
        return absl::InternalError(absl::StrCat("no repo ", argv[i]));
      }
      if (!text.empty()) absl::StrAppend(&text, "\n\n");
      absl::StrAppend(&text, "## ", argv[i], ":\n", found->second);
    }
    return text;
  }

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
    for (const auto &[path, contents] : Files()) Write(path, contents);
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

class CiKernelKeyActionsTest : public CiKernelKeyTest,
                               public testing::WithParamInterface<
                                   bedrock::NamedInput<std::string_view>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(CiKernelKeyActionsTest, ChangeTheKey) {
  std::string key = KeyNow();
  host_.aquery = GetParam().input;
  EXPECT_THAT(KeyNow(), Ne(key));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, CiKernelKeyActionsTest,
    testing::Values(
        bedrock::NamedInput<std::string_view>{
            "AnActionKeyChangesTheKey",
            R"({"actions":[{"actionKey":"bbb"},{"actionKey":"aac"}]})"},
        bedrock::NamedInput<std::string_view>{
            "AnAddedActionChangesTheKey",
            R"({"actions":[{"actionKey":"bbb"},{"actionKey":"aaa"},{"actionKey":"c"}]})"}),
    bedrock::CaseName());

struct ChangedFile {
  std::string_view name;
  std::string path;
  std::string_view contents;
};

class CiKernelKeySourceFileTest
    : public CiKernelKeyTest,
      public testing::WithParamInterface<ChangedFile> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(CiKernelKeySourceFileTest, ChangesTheKey) {
  std::string key = KeyNow();
  Write(GetParam().path, GetParam().contents);
  EXPECT_THAT(KeyNow(), Ne(key));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, CiKernelKeySourceFileTest,
    testing::Values(ChangedFile{"ASourceFilesContentsChangeTheKey", "a/b",
                                "alphA"},
                    ChangedFile{"EachFileGitListsChangesTheKey",
                                "third_party/llvm/x", "changed"}),
    bedrock::CaseName());

TEST_F(CiKernelKeyTest, AnotherListedSourceFileChangesTheKey) {
  std::string key = KeyNow();
  Write("d.txt", "delta");
  host_.query = absl::StrCat(host_.query, "//:d.txt\n");
  EXPECT_THAT(KeyNow(), Ne(key));
}

TEST_F(CiKernelKeyTest, EachNamedFilesContentsChangeTheKey) {
  std::string key = KeyNow();
  Write(".bazelversion", "changed");
  EXPECT_THAT(KeyNow(), Ne(key));
  Write(".bazelversion", "v");
  EXPECT_EQ(KeyNow(), key) << "restored";
}

// The point of the key: a change to the module that no kernel input follows
// (a dependency of the tests alone, as a library the guests do not boot)
// leaves the key, and so the cache, alone.
TEST_F(CiKernelKeyTest, TheModuleAndItsLockAreNotHashedWhole) {
  std::string key = KeyNow();
  Write("MODULE.bazel", R"(bazel_dep(name = "libfuse"))");
  Write("MODULE.bazel.lock", R"({"another": "lock"})");
  EXPECT_EQ(KeyNow(), key);
}

TEST_F(CiKernelKeyTest, ARepositoryTheKernelsDoNotUseLeavesTheKey) {
  std::string key = KeyNow();
  host_.definitions["@unused"] = "http_archive(unused 2)";
  host_.definitions["@new"] = "http_archive(new 1)";
  EXPECT_EQ(KeyNow(), key);
}

TEST_F(CiKernelKeyTest, ARepositoryTheKernelsUseChangesTheKey) {
  for (std::string_view repo : {"@absl", "@@gloop+"}) {
    std::string key = KeyNow();
    host_.definitions[std::string(repo)] = "http_archive(changed)";
    EXPECT_THAT(KeyNow(), Ne(key)) << repo;
    host_.definitions[std::string(repo)] =
        repo == "@absl" ? "http_archive(absl 1)" : "http_archive(gloop 1)";
    EXPECT_EQ(KeyNow(), key) << repo << " restored";
  }
}

TEST_F(CiKernelKeyTest, AnotherRepositoryTheKernelsUseChangesTheKey) {
  std::string key = KeyNow();
  host_.external_query = absl::StrCat(host_.external_query, "@unused//:z\n");
  EXPECT_THAT(KeyNow(), Ne(key));
}

TEST_F(CiKernelKeyTest, TheRepositoriesADefinitionLoadsFromAreHashedToo) {
  host_.definitions["@absl"] =
      absl::StrCat(R"(load("@@rules_x+//a:b.bzl", "c"))", "\n",
                   R"(Label("@@filemap_y//:f"))");
  host_.definitions["@@rules_x+"] = "http_archive(rules_x 1)";
  host_.definitions["@@filemap_y"] = "http_archive(filemap_y 1)";
  std::string key = KeyNow();
  host_.definitions["@@rules_x+"] = "http_archive(rules_x 2)";
  std::string rules_changed = KeyNow();
  EXPECT_THAT(rules_changed, Ne(key));
  host_.definitions["@@filemap_y"] = "http_archive(filemap_y 2)";
  EXPECT_THAT(KeyNow(), Ne(rules_changed));
}

TEST_F(CiKernelKeyTest, OddLabelsAndMentionsAreHandled) {
  host_.external_query = absl::StrCat(host_.external_query, "@nopackage\n");
  host_.definitions["@absl"] =
      absl::StrCat("Builtin or overridden repo located at: /here\n",
                   R"(Label("@@gloop+//:f") Label("@@a~b.c-d_E9+//:g") @@end)");
  host_.definitions["@@a~b.c-d_E9+"] = "http_archive(odd 1)";
  std::string key = KeyNow();
  // Where Bazel is installed is not an input of the kernels.
  host_.definitions["@absl"] =
      absl::StrCat("Builtin or overridden repo located at: /elsewhere\n",
                   R"(Label("@@gloop+//:f") Label("@@a~b.c-d_E9+//:g") @@end)");
  EXPECT_EQ(KeyNow(), key);
  host_.definitions["@@a~b.c-d_E9+"] = "http_archive(odd 2)";
  EXPECT_THAT(KeyNow(), Ne(key));
}

TEST_F(CiKernelKeyTest, TheMainRepositoryIsNotAskedAbout) {
  host_.external_query = absl::StrCat(host_.external_query, "@//:m\n");
  host_.definitions["@absl"] = R"(load("@@//third_party/llvm:llvm.bzl", "x"))";
  KeyNow();
  for (const std::vector<std::string> &argv : host_.asked) {
    EXPECT_THAT(argv, Not(Contains("@")));
    EXPECT_THAT(argv, Not(Contains("@@")));
  }
}

TEST_F(CiKernelKeyTest, AFailedExternalQueryIsRefused) {
  host_.external_query_fails = true;
  EXPECT_THAT(Key(), StatusIs(absl::StatusCode::kInternal));
}

TEST_F(CiKernelKeyTest, AFailedShowRepoIsRefused) {
  host_.mod_fails = true;
  EXPECT_THAT(Key(), StatusIs(absl::StatusCode::kInternal));
}

TEST_F(CiKernelKeyTest, ARepositoryThatIsNotDefinedIsRefused) {
  host_.external_query = absl::StrCat(host_.external_query, "@nowhere//:z\n");
  EXPECT_THAT(Key(), StatusIs(absl::StatusCode::kInternal));
}

TEST_F(CiKernelKeyTest, NoExternalRepositoryIsRefused) {
  host_.external_query = "";
  EXPECT_THAT(Key(), StatusIs(absl::StatusCode::kInternal,
                              HasSubstr("no external repository")));
}

// A Debian lock reaches the key only through the definitions of the
// repositories the kernels use: a lock of packages they do not use leaves it.
TEST_F(CiKernelKeyTest, ADebianLockIsNotHashedWhole) {
  KeyNow();
  for (const std::vector<std::string> &argv : host_.asked) {
    if (argv[0] != "git") continue;
    EXPECT_THAT(argv, Contains("third_party/llvm"));
    for (const std::string &word : argv) {
      EXPECT_THAT(word, Not(HasSubstr("debian")));
    }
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
  ASSERT_EQ(host_.asked.size(), 5u);
  for (const std::vector<std::string> &argv : host_.asked) {
    if (argv[0] == "git" || argv[kBazelCommand] == "mod") continue;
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

class CiKernelKeyNoSourceTest : public CiKernelKeyTest,
                                public testing::WithParamInterface<
                                    bedrock::NamedInput<std::string_view>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(CiKernelKeyNoSourceTest, IsRefused) {
  host_.query = GetParam().input;
  EXPECT_THAT(Key(), StatusIs(absl::StatusCode::kInternal,
                              HasSubstr("no source file")));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, CiKernelKeyNoSourceTest,
    testing::Values(
        bedrock::NamedInput<std::string_view>{"AnEmptySourceListIsRefused", ""},
        bedrock::NamedInput<std::string_view>{
            "ASourceListOfExternalRepositoriesAloneIsRefused",
            "@@external//:z\n"}),
    bedrock::CaseName());

// Kernels of another module, whose definition pins the module's files.
TEST_F(CiKernelKeyTest, KernelsOfAnotherModuleNeedNoSourceFileHere) {
  request_.targets = {"@gloop//third_party/linux:a"};
  host_.query = "";
  std::string key = KeyNow();
  host_.definitions["@@gloop+"] = "http_archive(gloop 2)";
  EXPECT_THAT(KeyNow(), Ne(key));
}

TEST_F(CiKernelKeyTest, OneKernelOfThisRepositoryNeedsASourceFile) {
  request_.targets = {"@gloop//third_party/linux:a", "//third_party/linux:b"};
  host_.query = "";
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
  ASSERT_THAT(syscalls::unlink(absl::StrCat(workspace_, "/.bazelversion")),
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

class Sha256sumFailedProgramTest : public Sha256sumProgramTest,
                                   public testing::WithParamInterface<
                                       bedrock::NamedInput<std::string_view>> {
};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(Sha256sumFailedProgramTest, IsRefused) {
  EXPECT_THAT(
      RunSha256sum(Script(GetParam().input), "abc"),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("sha256sum failed")));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Cases, Sha256sumFailedProgramTest,
                         testing::Values(
                             bedrock::NamedInput<std::string_view>{
                                 "AProgramThatExitsNonZeroIsRefused",
                                 "cat >/dev/null; exit 3"},
                             bedrock::NamedInput<std::string_view>{
                                 "AProgramThatPrintsTooLittleIsRefused",
                                 "cat >/dev/null; printf ab"}),
                         bedrock::CaseName());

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
