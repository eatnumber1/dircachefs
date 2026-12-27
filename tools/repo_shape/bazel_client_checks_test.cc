// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/bazel_client_checks.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/refusal_testonly.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::StartsWith;

constexpr std::string_view kClients = "tools/repo_shape_bazel_clients.txt";
constexpr std::string_view kGated = "python3 -I tools/agents/bazel_gate.py";

// What the check says of `text` in the file `path`, with the rows `rows` in the
// list.
std::vector<std::string> Clients(std::string_view path, std::string_view text,
                                 std::string_view rows = "") {
  return TextsOfRealRules(BazelThroughTheGate(SourceTree(
      {{std::string(path), std::string(text)},
       {std::string(kClients), absl::StrCat("# known\n\n", rows)}})));
}

struct Call {
  std::string_view line;
  std::string_view command;
};

TEST(BazelThroughTheGate, RefusesACallInAScriptByItsLine) {
  EXPECT_THAT(
      Clients("tools/x.sh", "set -e\nbazel test //x:y\n"),
      ElementsAre(
          AllOf(StartsWith("tools/x.sh:2: runs `bazel test` outside the gate"),
                HasSubstr(absl::StrCat("fix: put `", kGated, "` before it")))));
}

TEST(BazelThroughTheGate, SeesEachPlaceWhereACommandStarts) {
  for (const Call &call : std::vector<Call>{
           {.line = "labels=$(bazel query //x)", .command = "query"},
           {.line = "cd d && bazel build //x", .command = "build"},
           {.line = "make || bazel info output_base", .command = "info"},
           {.line = "x | bazel run //x", .command = "run"},
           {.line = "if bazel test //x; then :; fi", .command = "test"},
           {.line = "exec bazel shutdown", .command = "shutdown"},
           {.line = "A=1 bazel shutdown", .command = "shutdown"},
           {.line = "bazel --output_base=/o build //x", .command = "build"},
           {.line = "bazel --output_base /o build //x", .command = "build"},
           {.line = "bazel --bazelrc /rc --max_idle_secs 5 test //x",
            .command = "test"},
           {.line = "bazel --batch --output_user_root /u shutdown",
            .command = "shutdown"},
           {.line = "bazelisk run //x", .command = "run"},
           {.line = "bazel test //x # and then", .command = "test"},
           {.line = R"sh(echo "$(bazel info)")sh", .command = "info"}}) {
    EXPECT_THAT(
        Clients("bench/x.bash", call.line),
        ElementsAre(HasSubstr(absl::StrCat("runs `bazel ", call.command, "`"))))
        << call.line;
  }
}

TEST(BazelThroughTheGate, TakesACallThroughTheGate) {
  EXPECT_THAT(Clients("tools/x.sh", absl::StrCat(kGated, " bazel test //x\n")),
              IsEmpty());
  EXPECT_THAT(Clients("tools/x.sh", absl::StrCat("BAZEL=(", kGated, " bazel)\n",
                                                 R"("${BAZEL[@]}" query //x)")),
              IsEmpty());
  EXPECT_THAT(Clients(".github/workflows/x.yml",
                      absl::StrCat("      - run: ", kGated, " bazel run //x")),
              IsEmpty());
  EXPECT_THAT(Clients("tools/x.py",
                      "GATE = ['python3', '-I', 'g.py', 'bazel']\n"
                      "run(GATE + ['build', '//x'])\n"
                      "run([sys.executable, '-I', 'g.py', 'bazel', 'test'])\n"),
              IsEmpty());
}

TEST(BazelThroughTheGate, TakesTextAboutBazel) {
  EXPECT_THAT(Clients("tools/x.sh",
                      "# bazel test //x is what CI runs\n"
                      "echo \"run bazel test //x\"\n"
                      "echo 'bazel build //x failed'\n"
                      "command -v bazel\nbazel_args=(a)\nBAZEL_TEST=1\n"
                      "bazel --version\nbazel\nbazel x\nA=1\n"),
              IsEmpty());
  EXPECT_THAT(Clients("tools/x.py", "# run(['bazel', 'build'])\n"), IsEmpty());
  EXPECT_THAT(Clients("tools/x.py", "f([bazel, output])\n"), IsEmpty());
  EXPECT_THAT(Clients("tools/x.cc", "Paths paths = {bazel, output};\n"),
              IsEmpty());
  EXPECT_THAT(Clients("tools/x.cc",
                      "// {\"bazel\", \"test\"}\n/* {\"bazel\", \"test\"}\n"
                      " * {\"bazel\", \"test\"}\n"),
              IsEmpty());
}

TEST(BazelThroughTheGate, RefusesACallInAWorkflow) {
  EXPECT_THAT(
      Clients(".github/workflows/x.yml",
              "      - run: bazel run //x\n      - run: |\n"
              "          ls\n          bazel shutdown\n"),
      ElementsAre(
          StartsWith(".github/workflows/x.yml:1: runs `bazel run`"),
          StartsWith(".github/workflows/x.yml:4: runs `bazel shutdown`")));
}

TEST(BazelThroughTheGate, RefusesAListOfArgumentsThatStartsWithBazel) {
  for (const Call &call : std::vector<Call>{
           {.line = R"(run(["bazel", "build", "//x"]))", .command = "build"},
           {.line = R"(run(["bazel", *args]))", .command = "..."},
           {.line = "run(['bazelisk', 'test'])", .command = "test"},
           {.line = R"(run(["bazel"] + rest))", .command = "..."},
           {.line = R"(run([bazel_bin, "shutdown"]))",
            .command = "shutdown"}}) {
    EXPECT_THAT(
        Clients("tools/x.py", call.line),
        ElementsAre(HasSubstr(absl::StrCat("runs `bazel ", call.command, "`"))))
        << call.line;
  }
  for (std::string_view line :
       {R"(auto argv = {"bazel", "test", "//x"};)", R"(Run({bazel, "test"});)",
        R"(Run({options.bazel_path, "test"});)"}) {
    EXPECT_THAT(Clients("test/x.cc", line),
                ElementsAre(HasSubstr("runs `bazel test`")))
        << line;
  }
}

TEST(BazelThroughTheGate, DoesNotReadATestOrAnotherDirectory) {
  EXPECT_THAT(Clients("tools/x_test.py", "run(['bazel', 'test'])\n"),
              IsEmpty());
  EXPECT_THAT(Clients("docs/x.sh", "bazel test //x\n"), IsEmpty());
  EXPECT_THAT(Clients("tools/x.md", "bazel test //x\n"), IsEmpty());
}

TEST(BazelThroughTheGate, TakesAListedFile) {
  EXPECT_THAT(Clients("tools/x.sh", "bazel shutdown\n",
                      "tools/x.sh | stops the idle servers of others\n"),
              IsEmpty());
}

TEST(BazelThroughTheGate, RefusesAStaleRow) {
  EXPECT_THAT(Clients("tools/x.sh", "ls\n",
                      "tools/x.sh | stops the idle servers of others\n"),
              ElementsAre(StartsWith(absl::StrCat(
                  kClients,
                  ": lists tools/x.sh, which runs no Bazel outside the gate "
                  "(the list only shrinks)"))));
  EXPECT_THAT(Clients("tools/x.sh", "ls\n",
                      "tools/gone.sh | it was deleted long ago\n"),
              ElementsAre(HasSubstr("tools/gone.sh, which does not exist")));
}

TEST(BazelThroughTheGate, WantsAReasonInEachRow) {
  for (std::string_view row :
       {"tools/x.sh", "tools/x.sh |", "tools/x.sh | it needs none"}) {
    EXPECT_THAT(Clients("tools/x.sh", "bazel shutdown\n", row),
                ElementsAre(HasSubstr("a row for tools/x.sh without a reason"),
                            HasSubstr("runs `bazel shutdown`")))
        << row;
  }
}

TEST(BazelThroughTheGate, RefusesASecondRowForAFile) {
  EXPECT_THAT(Clients("tools/x.sh", "bazel shutdown\n",
                      "tools/x.sh | one reason of some words\n"
                      "tools/x.sh | another reason of some words\n"),
              ElementsAre(HasSubstr("lists tools/x.sh twice")));
}

TEST(BazelThroughTheGate, WantsTheList) {
  EXPECT_THAT(TextsOfRealRules(BazelThroughTheGate(SourceTree({}))),
              ElementsAre(StartsWith(absl::StrCat(kClients, ": is missing"))));
}

}  // namespace
}  // namespace dcfs
