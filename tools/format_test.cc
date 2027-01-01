// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every C, C++ and Bazel file of the tree is formatted, and the unit tests of
// tools/format.h. The files checked are the test's declared data ($CPP_FILES
// and $BAZEL_FILES), not the checkout, so the verdict is cached and a remote
// executor can give it; //tools:tree_files_test says that they are the ones git
// tracks.
#include "tools/format.h"

#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"
#include "weakens/command_runner.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::FieldsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

constexpr std::string_view kUnformatted = "int main( void ){return 0;}\n";
constexpr std::string_view kFormatted = "int main(void) { return 0; }\n";

constexpr std::string_view kUnformattedBazel = "x = [ 'b',\n'a']\n";
constexpr std::string_view kFormattedBazel =
    "x = [\n    \"b\",\n    \"a\",\n]\n";

Formatters PinnedFormatters() {
  return {.clang_format = ScriptPathFromEnv("CLANG_FORMAT"),
          .style = ScriptPathFromEnv("STYLE"),
          .buildifier = ScriptPathFromEnv("BUILDIFIER")};
}

// Checks the files that the environment variable `variable` names.
void ExpectFormatted(std::string_view variable) {
  ASSERT_OK_AND_ASSIGN(std::string carried,
                       ScriptReadFile("tools/carried_copies.txt"));
  std::vector<std::string> files = FilesToFormat(
      absl::StrSplit(ScriptEnv(variable), ' ', absl::SkipEmpty()), carried);
  ASSERT_THAT(files, Not(IsEmpty()));
  ProcessRunner runner("");
  ASSERT_OK_AND_ASSIGN(FormatVerdict verdict,
                       CheckFormat(runner, PinnedFormatters(), ".", files));
  EXPECT_THAT(verdict.unformatted, IsEmpty())
      << verdict.unformatted.size() << " of " << files.size()
      << " files need formatting; run bazel run //tools:format; see "
         "docs/rules/style/formatting-enforced.md";
}

class FormattedFilesTest
    : public testing::TestWithParam<bedrock::NamedInput<std::string_view>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(FormattedFilesTest, EveryFileIsFormatted) {
  ExpectFormatted(GetParam().input);
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, FormattedFilesTest,
    testing::Values(
        bedrock::NamedInput<std::string_view>{"CAndCxx", "CPP_FILES"},
        bedrock::NamedInput<std::string_view>{"Bazel", "BAZEL_FILES"}),
    bedrock::CaseName());

TEST(FormatTest, TheKnownBadFixtureIsNotFormatted) {
  ProcessRunner runner("");
  ASSERT_OK_AND_ASSIGN(FormatVerdict verdict,
                       CheckFormat(runner, PinnedFormatters(), ".",
                                   {std::string(kFormatFixture)}));
  EXPECT_THAT(verdict.unformatted, ElementsAre(kFormatFixture));
}

TEST(FormatTest, NoFileIsFormattedAndAFormatterThatFailsIsAnError) {
  ProcessRunner runner("");
  EXPECT_THAT(CheckFormat(runner, PinnedFormatters(), ".", {}),
              IsOkAndHolds(FieldsAre(IsEmpty(), "")));
  EXPECT_THAT(Format(runner, PinnedFormatters(), ".", {}), IsOk());
  for (std::string_view file : {"file.cc", "file.bzl"}) {
    std::vector<std::string> none = {absl::StrCat("no/such/", file)};
    EXPECT_THAT(CheckFormat(runner, PinnedFormatters(), ".", none),
                StatusIs(absl::StatusCode::kInternal, HasSubstr(file)));
    EXPECT_THAT(Format(runner, PinnedFormatters(), ".", none),
                StatusIs(absl::StatusCode::kInternal, HasSubstr(file)));
  }
}

TEST(FilesToFormatTest, OursAndModifiedCopiesButNoFixture) {
  EXPECT_THAT(
      FilesToFormat(
          {"a.cc", "a.h", "a.c", "a.py", "README.md",
           "tools/format_bad_fixture.cc", "tools/mutation/fixture.cc",
           "tools/style_matchers/x_bad.cc", "tools/style_matchers/x_good.cc",
           "dcfs/x_bad.cc", "tools/up.c", "third_party/x/copy.c",
           "third_party/x/shim.c"},
          "# path | unmodified | upstream | pin | sha256\n"
          "tools/up.c | unmodified | x | y | 0\n"
          "third_party/x/copy.c | modified | x | y | 0\n"
          "third_party/x/shim.c | ours | - | - | -\n"),
      ElementsAre("a.cc", "a.h", "a.c", "tools/style_matchers/x_good.cc",
                  "dcfs/x_bad.cc", "third_party/x/copy.c",
                  "third_party/x/shim.c"));
}

TEST(FilesToFormatTest, EveryKindOfBazelFileButNoUnmodifiedCopy) {
  EXPECT_THAT(
      FilesToFormat({".bazelrc", ".bazelversion", "BUILD.bazel", "MODULE.bazel",
                     "MODULE.bazel.lock", "a/BUILD", "a/b.bzl", "a/copy.bzl",
                     "third_party/x/BUILD.x", "third_party/x/y.BUILD",
                     "tools/BUILDING.md", "tools/bazel"},
                    "a/copy.bzl | unmodified | x | y | 0\n"),
      ElementsAre("BUILD.bazel", "MODULE.bazel", "a/BUILD", "a/b.bzl",
                  "third_party/x/BUILD.x", "third_party/x/y.BUILD"));
}

// A checkout of its own for each test. The build rule gives git an environment
// without the user's configuration and without maintenance in the background,
// which could outlive the test.
class CheckoutTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(root_, ScriptNewDirectory("checkout"));
    Put("tools/carried_copies.txt", "# none\n");
    Put("dcfs/a.cc", kUnformatted);
    Put("dcfs/b.cc", kUnformatted);
    Put("dcfs/c.cc", kUnformatted);
    Git({"init", "-q"});
    Git({"add", "-A"});
    Git({"commit", "-q", "-m", "main"});
  }

  // Makes the commit the checkout is at the main its origin has.
  void HeadIsMain() { Git({"update-ref", "refs/remotes/origin/main", "HEAD"}); }

  void Put(std::string_view path, std::string_view text) const {
    ASSERT_THAT(ScriptWriteFile(absl::StrCat(root_, "/", path), text), IsOk());
  }

  // What git prints in the checkout, or in the one at `directory`.
  std::string Git(std::initializer_list<std::string_view> arguments,
                  std::string_view directory = {}) {
    std::vector<std::string> argv = {
        "git", "-C", std::string(directory.empty() ? root_ : directory)};
    argv.insert(argv.end(), arguments.begin(), arguments.end());
    absl::StatusOr<CommandResult> result = runner_.Run(argv);
    EXPECT_THAT(result,
                IsOkAndHolds(testing::Field(&CommandResult::exit_code, 0)));
    return std::string(absl::StripAsciiWhitespace(result->output));
  }

  std::string root_;
  ProcessRunner runner_ = ProcessRunner(ScriptEnv("PATH"));
};

TEST_F(CheckoutTest, GitDoesNoWorkInTheBackground) {
  EXPECT_EQ(Git({"config", "--get", "maintenance.auto"}), "false");
  EXPECT_EQ(Git({"config", "--get", "gc.auto"}), "0");
}

TEST_F(CheckoutTest, TheTrackedFilesAreFormattedInPlace) {
  Put("dcfs/not_tracked.cc", kUnformatted);
  Put("tools/carried_copies.txt", "dcfs/c.cc | unmodified | x | y | 0\n");
  std::vector<std::string> files = {"dcfs/a.cc", "dcfs/b.cc"};
  EXPECT_THAT(TrackedFilesToFormat(runner_, root_), IsOkAndHolds(files));
  ASSERT_OK_AND_ASSIGN(FormatVerdict before,
                       CheckFormat(runner_, PinnedFormatters(), root_, files));
  EXPECT_EQ(before.unformatted, files);
  ASSERT_THAT(Format(runner_, PinnedFormatters(), root_, files), IsOk());
  EXPECT_THAT(ScriptReadFile(absl::StrCat(root_, "/dcfs/a.cc")),
              IsOkAndHolds(kFormatted));
  EXPECT_THAT(CheckFormat(runner_, PinnedFormatters(), root_, files),
              IsOkAndHolds(FieldsAre(IsEmpty(), "")));
}

TEST_F(CheckoutTest, ABazelFileIsFormattedWithBuildifier) {
  Put("dcfs/BUILD.bazel", kUnformattedBazel);
  Put("dcfs/x.bzl", kFormattedBazel);
  // One that the formatter may not follow.
  Put(".buildifier.json", R"({"mode": "diff"})");
  std::vector<std::string> files = {"dcfs/BUILD.bazel", "dcfs/a.cc",
                                    "dcfs/x.bzl"};
  EXPECT_THAT(CheckFormat(runner_, PinnedFormatters(), root_, files),
              IsOkAndHolds(testing::Field(
                  &FormatVerdict::unformatted,
                  ElementsAre("dcfs/BUILD.bazel", "dcfs/a.cc"))));
  ASSERT_THAT(Format(runner_, PinnedFormatters(), root_, files), IsOk());
  EXPECT_THAT(ScriptReadFile(absl::StrCat(root_, "/dcfs/BUILD.bazel")),
              IsOkAndHolds(kFormattedBazel));
  EXPECT_THAT(CheckFormat(runner_, PinnedFormatters(), root_, files),
              IsOkAndHolds(FieldsAre(IsEmpty(), "")));
}

TEST_F(CheckoutTest, ABazelFileThatDoesNotParseIsNotFormatted) {
  Put("dcfs/x.bzl", "x = (\n");
  EXPECT_THAT(CheckFormat(runner_, PinnedFormatters(), root_, {"dcfs/x.bzl"}),
              IsOkAndHolds(FieldsAre(ElementsAre("dcfs/x.bzl"),
                                     HasSubstr("x.bzl:3:1: syntax error"))));
  EXPECT_THAT(Format(runner_, PinnedFormatters(), root_, {"dcfs/x.bzl"}),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("syntax error")));
}

TEST_F(CheckoutTest, ARunTakesTheFilesOfTheBranchAndTheTreeAlone) {
  HeadIsMain();
  EXPECT_THAT(ChangedFilesToFormat(runner_, root_), IsOkAndHolds(IsEmpty()));
  Put("dcfs/a.cc", "int a;\n");
  Git({"commit", "-q", "-am", "committed on the branch"});
  Put("dcfs/b.cc", "int b;\n");
  Put("dcfs/new.h", kUnformatted);
  Git({"add", "dcfs/new.h"});
  Git({"rm", "-q", "dcfs/c.cc"});
  Put("dcfs/not_added_yet.cc", kUnformatted);
  Put(".gitignore", "ignored.cc\n");
  Put("dcfs/ignored.cc", kUnformatted);
  Put("docs/x.md", "x\n");
  Git({"add", "docs/x.md"});
  EXPECT_THAT(ChangedFilesToFormat(runner_, root_),
              IsOkAndHolds(ElementsAre("dcfs/a.cc", "dcfs/b.cc", "dcfs/new.h",
                                       "dcfs/not_added_yet.cc")));
}

TEST_F(CheckoutTest, WhatMainGotSinceIsNotTheBranchs) {
  std::string start = Git({"rev-parse", "HEAD"});
  Put("dcfs/b.cc", "int main_only;\n");
  Git({"commit", "-q", "-am", "main goes on"});
  HeadIsMain();
  Git({"reset", "-q", "--hard", start});
  Put("dcfs/a.cc", "int a;\n");
  EXPECT_THAT(ChangedFilesToFormat(runner_, root_),
              IsOkAndHolds(ElementsAre("dcfs/a.cc")));
}

// A runner whose programs print a warning before their answer, as git does
// when it cannot read a configuration file. It keeps their arguments.
class WarningRunner : public CommandRunner {
 public:
  absl::StatusOr<CommandResult> Run(
      std::span<const std::string> argv) override {
    arguments_.insert(arguments_.end(), argv.begin(), argv.end());
    ASSIGN_OR_RETURN(CommandResult result, runner_.Run(argv));
    result.output.insert(0, "warning: unable to access a file\n");
    return result;
  }

  const std::vector<std::string> &arguments() const { return arguments_; }

 private:
  std::vector<std::string> arguments_;
  ProcessRunner runner_ = ProcessRunner(ScriptEnv("PATH"));
};

TEST_F(CheckoutTest, ALaneThatHasNotFetchedMainLatelyDoesSoFirst) {
  // With an old origin/main, a style that main changed since would look like
  // the branch's own change.
  Git({"branch", "-q", "-M", "main"});
  ASSERT_OK_AND_ASSIGN(std::string lane, ScriptNewDirectory("lane"));
  Git({"clone", "-q", root_, lane});
  Put(".clang-format", "x\n");
  Git({"add", ".clang-format"});
  Git({"commit", "-q", "-m", "main has another style"});
  Git({"pull", "-q", root_, "main"}, lane);
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(lane, "/dcfs/a.cc"), "int a;\n"),
              IsOk());
  WarningRunner warning;
  EXPECT_THAT(ChangedFilesToFormat(warning, lane),
              IsOkAndHolds(ElementsAre("dcfs/a.cc")));
}

TEST_F(CheckoutTest, AWarningOfGitsIsNotItsAnswer) {
  HeadIsMain();
  Put("dcfs/a.cc", absl::StrCat(kUnformatted, "\n"));
  WarningRunner warning;
  EXPECT_THAT(ChangedFilesToFormat(warning, root_),
              IsOkAndHolds(ElementsAre("dcfs/a.cc")));
}

TEST_F(CheckoutTest, AnotherStyleClangFormatOrListOfCopiesTakesEveryFile) {
  HeadIsMain();
  std::vector<std::string> main = {"dcfs/a.cc", "dcfs/b.cc", "dcfs/c.cc"};
  for (std::string_view path :
       {".clang-format", "MODULE.bazel", "MODULE.bazel.lock",
        "third_party/llvm/x.BUILD", "tools/carried_copies.txt"}) {
    Put(path, "# changed\n");
    Git({"add", path});
    // The changed file too, if it is one to format.
    std::vector<std::string> expected = FilesToFormat({std::string(path)}, "");
    expected.insert(expected.end(), main.begin(), main.end());
    EXPECT_THAT(ChangedFilesToFormat(runner_, root_),
                IsOkAndHolds(testing::UnorderedElementsAreArray(expected)))
        << path;
    Git({"reset", "-q", "--hard"});
  }
  EXPECT_THAT(ChangedFilesToFormat(runner_, root_), IsOkAndHolds(IsEmpty()));
}

TEST_F(CheckoutTest, ACheckoutThatKnowsNoMainTakesEveryFile) {
  EXPECT_THAT(ChangedFilesToFormat(runner_, root_),
              IsOkAndHolds(ElementsAre("dcfs/a.cc", "dcfs/b.cc", "dcfs/c.cc")));
}

// A runner that starts no program from the one numbered `first_bad` on (from
// 0), or whose programs exit with 1 from there.
class FailingRunner : public CommandRunner {
 public:
  FailingRunner(int first_bad, bool starts)
      : first_bad_(first_bad), starts_(starts) {}

  absl::StatusOr<CommandResult> Run(
      std::span<const std::string> argv) override {
    if (runs_++ < first_bad_) return runner_.Run(argv);
    if (starts_) return CommandResult{.exit_code = 1, .output = "it failed"};
    return NotFoundErrorBuilder() << "not started";
  }

 private:
  int first_bad_;
  bool starts_;
  int runs_ = 0;
  ProcessRunner runner_ = ProcessRunner(ScriptEnv("PATH"));
};

TEST_F(CheckoutTest, AProgramThatDoesNotStartIsAnError) {
  HeadIsMain();
  // The origin's address, the start of the branch, what differs from it and
  // what is new.
  constexpr int kPrograms = 4;
  for (int i = 0; i < kPrograms; ++i) {
    FailingRunner runner(i, /*starts=*/false);
    EXPECT_THAT(ChangedFilesToFormat(runner, root_),
                StatusIs(absl::StatusCode::kNotFound))
        << i;
  }
  FailingRunner none(0, /*starts=*/false);
  EXPECT_THAT(TrackedFilesToFormat(none, root_),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(CheckFormat(none, PinnedFormatters(), root_, {"dcfs/a.cc"}),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(Format(none, PinnedFormatters(), root_, {"dcfs/a.cc"}),
              StatusIs(absl::StatusCode::kNotFound));

  FailingRunner last(kPrograms - 1, /*starts=*/true);
  EXPECT_THAT(
      ChangedFilesToFormat(last, root_),
      StatusIs(absl::StatusCode::kInternal,
               HasSubstr("cannot list what the branch changes: it failed")));
}

TEST_F(CheckoutTest, AnOriginOnAnotherMachineIsNotFetched) {
  HeadIsMain();
  WarningRunner runner;
  // Without an origin, git answers with the word "origin" and no error.
  EXPECT_THAT(ChangedFilesToFormat(runner, root_), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(runner.arguments(), Not(Contains("fetch")));
  Git({"remote", "add", "origin", "https://localhost/none"});
  EXPECT_THAT(ChangedFilesToFormat(runner, root_), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(runner.arguments(), Contains("--get-url"));
  EXPECT_THAT(runner.arguments(), Not(Contains("fetch")));
}

TEST_F(CheckoutTest, ATreeWithoutAListOfCopiesIsAnError) {
  Git({"rm", "-q", "tools/carried_copies.txt"});
  EXPECT_THAT(TrackedFilesToFormat(runner_, root_),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(CheckoutTest, WhatGitCannotListIsAnError) {
  ASSERT_OK_AND_ASSIGN(std::string empty, ScriptNewDirectory("empty"));
  EXPECT_THAT(TrackedFilesToFormat(runner_, empty),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("git ls-files")));
  HeadIsMain();
  Put(".git/index", "not an index");
  EXPECT_THAT(ChangedFilesToFormat(runner_, root_),
              StatusIs(absl::StatusCode::kInternal,
                       HasSubstr("git cannot list what the branch changes")));
}

class FormatProgramTest : public CheckoutTest {
 protected:
  absl::StatusOr<ScriptOutcome> Run(std::vector<std::string> arguments) const {
    Formatters pinned = PinnedFormatters();
    arguments.insert(arguments.begin(),
                     {absl::StrCat("--clang-format=", pinned.clang_format),
                      absl::StrCat("--style=", pinned.style),
                      absl::StrCat("--buildifier=", pinned.buildifier)});
    std::vector<std::pair<std::string, std::string>> environment = {
        {"BUILD_WORKSPACE_DIRECTORY", root_}};
    return RunScript(ScriptPathFromEnv("FORMAT"), arguments,
                     {.environment = environment});
  }
};

TEST_F(FormatProgramTest, FormatsWhatChangedOrAllAndChecksAll) {
  HeadIsMain();
  Put("dcfs/a.cc", absl::StrCat(kUnformatted, "\n"));
  EXPECT_THAT(Run({}), IsOkAndHolds(FieldsAre(0, "format: 1 files\n")));
  EXPECT_THAT(ScriptReadFile(absl::StrCat(root_, "/dcfs/a.cc")),
              IsOkAndHolds(kFormatted));
  EXPECT_THAT(
      Run({"--check"}),
      IsOkAndHolds(FieldsAre(1, HasSubstr("2 of 3 files need formatting\n"))));
  EXPECT_THAT(Run({"--all"}), IsOkAndHolds(FieldsAre(0, "format: 3 files\n")));
  EXPECT_THAT(Run({"--check"}),
              IsOkAndHolds(FieldsAre(0, "0 of 3 files need formatting\n")));
}

TEST_F(FormatProgramTest, AWrongArgumentAndAFailureExitWith2) {
  EXPECT_THAT(Run({"--chekc"}),
              IsOkAndHolds(FieldsAre(2, HasSubstr("no such option: --chekc"))));
  EXPECT_THAT(Run({"--root="}),
              IsOkAndHolds(FieldsAre(2, HasSubstr("usage: "))));
  EXPECT_THAT(Run({"--root=/no/such/directory"}),
              IsOkAndHolds(FieldsAre(2, HasSubstr("git ls-files"))));
  for (std::string_view empty :
       {"--clang-format=", "--style=", "--buildifier="}) {
    EXPECT_THAT(Run({std::string(empty)}),
                IsOkAndHolds(FieldsAre(2, HasSubstr("usage: "))));
  }
  EXPECT_THAT(Run({"--check", "--root=/no/such/directory"}),
              IsOkAndHolds(FieldsAre(2, HasSubstr("git ls-files"))));
  EXPECT_THAT(Run({"--check", "--clang-format=/no/such/program"}),
              IsOkAndHolds(FieldsAre(2, HasSubstr("exited with 127"))));
}

}  // namespace
}  // namespace dcfs
