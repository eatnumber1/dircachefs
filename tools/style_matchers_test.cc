// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The matchers of tools/style_matchers and .clang-tidy against their known-bad
// and known-good fixtures, in the lint's real outputs, and the text of the
// matcher files.
//
// Arguments: approved_macros.txt, .clang-tidy, raw_syscalls_names.txt, the
// matcher files, the fixtures, and the outputs that the lint and clang-query
// wrote of them.
#include <array>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/strip.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "tools/style/fixtures.h"
#include "tools/style/query_files.h"
#include "tools/style/rule_fixes.h"
#include "tools/style/test_arguments.h"
#include "tools/style/tidy_output.h"
#include "tools/style/verdict.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::UnorderedElementsAre;

constexpr std::string_view kUncompilableHeader = "not_self_contained.h";

absl::StatusOr<Sources> Fixtures() {
  static constexpr std::array<std::string_view, 1> kSuffixes = {".cc"};
  return ArgumentTexts(kSuffixes);
}

// The clang-tidy outputs of the fixtures; the header that does not compile
// alone has a test of its own.
std::vector<std::string> FixtureOutputs() {
  static constexpr std::array<std::string_view, 1> kSuffixes = {".tidy.txt"};
  std::vector<std::string> outputs = ArgumentsWithSuffix(kSuffixes);
  std::erase_if(outputs, [](std::string_view path) {
    return absl::StrContains(path, "/not_self_contained");
  });
  return outputs;
}

absl::StatusOr<QueryFiles> Queries() {
  static constexpr std::array<std::string_view, 1> kSuffixes = {".query"};
  absl::btree_map<std::string, std::string> texts;
  ASSIGN_OR_RETURN(texts, ArgumentTexts(kSuffixes));
  QueryFiles queries;
  for (const auto &[path, text] : texts) {
    std::string_view name = path;
    name.remove_prefix(name.rfind('/') + 1);
    queries.try_emplace(std::string(absl::StripSuffix(name, ".query")), text);
  }
  return queries;
}

// The path filter of matcher `rule` that has `part` in it.
absl::StatusOr<std::string> PathFilter(std::string_view rule,
                                       std::string_view part) {
  ASSIGN_OR_RETURN(std::string query,
                   ArgumentText(absl::StrCat("/", rule, ".query")));
  static const absl::NoDestructor<RE2> kFilter(
      R"re(isExpansionInFileMatching\("([^"]*)"\))re");
  std::string_view rest = query;
  std::string filter;
  while (RE2::FindAndConsume(&rest, *kFilter, &filter)) {
    if (absl::StrContains(filter, part)) {
      return filter;
    }
  }
  return NotFoundErrorBuilder()
         << rule << ".query has no isExpansionInFileMatching(...) with " << part
         << "; fix: give it one that names those files";
}

// Which of `paths` the filter takes.
std::vector<std::string_view> Taken(const std::string &filter,
                                    std::span<const std::string_view> paths) {
  RE2 pattern(filter);
  std::vector<std::string_view> taken;
  for (std::string_view path : paths) {
    if (RE2::PartialMatch(path, pattern)) {
      taken.push_back(path);
    }
  }
  return taken;
}

TEST(StyleMatchersTest, ReportTheBadFixturesAndNotTheGoodOnes) {
  ASSERT_OK_AND_ASSIGN(Sources fixtures, Fixtures());
  ASSERT_OK_AND_ASSIGN(std::string macros,
                       ArgumentText("/approved_macros.txt"));
  ASSERT_OK_AND_ASSIGN(LintFindings found,
                       ReadLintFindings(FixtureOutputs(), macros, fixtures));
  EXPECT_THAT(found.failures, IsEmpty()) << absl::StrJoin(found.failures, "\n");
  std::vector<std::string> problems = FixtureProblems(found.findings, fixtures);
  EXPECT_THAT(problems, IsEmpty()) << absl::StrJoin(problems, "\n");
}

// A good fixture only has to have no report, so one that no target compiles
// would pass unseen.
TEST(StyleMatchersTest, EveryFixtureIsAnalysed) {
  ASSERT_OK_AND_ASSIGN(Sources fixtures, Fixtures());
  ASSERT_THAT(fixtures, Not(IsEmpty()));
  absl::btree_set<std::string> analysed = AnalysedFiles(FixtureOutputs());
  for (const auto &[path, text] : fixtures) {
    EXPECT_THAT(analysed, Contains(path))
        << "no clang-tidy output; fix: make a target of "
           "tools/style_matchers/BUILD.bazel compile it, and list the target "
           "in :matcher_findings";
  }
}

TEST(StyleMatchersTest, TheConfigurationHasACheckForEachRule) {
  ASSERT_OK_AND_ASSIGN(QueryFiles queries, Queries());
  ASSERT_OK_AND_ASSIGN(std::string names,
                       ArgumentText("/raw_syscalls_names.txt"));
  ASSERT_OK_AND_ASSIGN(
      std::string config,
      TidyConfig("Checks: >\n  -*,\n  misc-*\n", queries, names));
  for (std::string_view rule : MatcherRules()) {
    EXPECT_THAT(
        config,
        HasSubstr(absl::StrCat(
            "  - Name: ", absl::StrReplaceAll(rule, {{"_", "-"}}), "\n")));
  }
  EXPECT_THAT(config, HasSubstr("  - Name: function\n"));
}

TEST(StyleMatchersTest, EachNamesTheSectionItEnforces) {
  ASSERT_OK_AND_ASSIGN(QueryFiles queries, Queries());
  std::vector<std::string> problems = QueryFileProblems(queries);
  EXPECT_THAT(problems, IsEmpty()) << absl::StrJoin(problems, "\n");
}

TEST(StyleMatchersTest, EachIsFixedByARuleThatIsWritten) {
  for (std::string_view rule : MatcherRules()) {
    std::string fix = RuleFix(rule);
    EXPECT_THAT(ReadFileToString(fix.substr(fix.rfind(' ') + 1)),
                IsOkAndHolds(Not(IsEmpty())))
        << fix;
  }
}

TEST(StyleMatchersTest, EachThatAsksForATypeHasAnAliasFixture) {
  ASSERT_OK_AND_ASSIGN(QueryFiles queries, Queries());
  ASSERT_OK_AND_ASSIGN(Sources fixtures, Fixtures());
  std::vector<std::string> problems = AliasFixtureProblems(queries, fixtures);
  EXPECT_THAT(problems, IsEmpty()) << absl::StrJoin(problems, "\n");
}

// clang-tidy reports in the headers of our trees and in no others, and the
// checker keeps the findings of the same trees.
TEST(TidyConfigurationTest, ReadsTheHeadersOfTheTreesTheCheckerJudges) {
  ASSERT_OK_AND_ASSIGN(std::string config, ArgumentText(".clang-tidy"));
  std::string_view ours = kOurPaths;
  ASSERT_TRUE(absl::ConsumePrefix(&ours, "^"));
  EXPECT_THAT(config, HasSubstr(absl::StrCat("\nHeaderFilterRegex: '^(\\./)?",
                                             ours, "'\n")));
}

TEST(PathFilterTest, TheBackingLayerIsWhereItsCallsAreRead) {
  ASSERT_OK_AND_ASSIGN(std::string filter,
                       PathFilter("door_twin_call", "backing_syscalls"));
  static constexpr std::array<std::string_view, 4> kTaken = {
      "bedrock/backing_syscalls.cc", "bedrock/backing_syscalls.h",
      "./bedrock/backing_syscalls.cc",
      "/x/execroot/_main/bedrock/backing_syscalls.cc"};
  static constexpr std::array<std::string_view, 3> kLeft = {
      "dcfs/backing.cc", "dcfs/backing_syscalls_test.cc",
      "bedrock/syscalls.cc"};
  EXPECT_THAT(Taken(filter, kTaken), ElementsAreArray(kTaken));
  EXPECT_THAT(Taken(filter, kLeft), IsEmpty());
}

TEST(PathFilterTest, ACharPointerMayLeaveInTheExitFiles) {
  ASSERT_OK_AND_ASSIGN(std::string filter,
                       PathFilter("char_pointer_string", "dcfs/(syscalls"));
  static constexpr std::array<std::string_view, 8> kTaken = {
      "bedrock/syscalls.cc",         "dcfs/syscalls_flock.cc",
      "bedrock/syscalls_process.cc", "dcfs/sqlite.cc",
      "dcfs/sqlite_files_at.cc",     "fusewire/fuse_request.cc",
      "./bedrock/syscalls.cc",       "/x/execroot/_main/dcfs/sqlite.cc"};
  static constexpr std::array<std::string_view, 16> kLeft = {
      "bedrock/syscalls.h",
      "dcfs/syscalls_flock.h",
      "bedrock/syscalls_process.h",
      "dcfs/sqlite.h",
      "fusewire/fuse_request.h",
      "bedrock/backing_syscalls.cc",
      "bedrock/backing_syscalls.h",
      "dcfs/fuse_ops.cc",
      "dcfs/syscalls_test.cc",
      "dcfs/syscalls_process_test.cc",
      "dcfs/sqlite_test.cc",
      "fusewire/fuse_request_test.cc",
      "dcfs/sqlite_files_at.h",
      "dcfs/sqlite_files_at_test.cc",
      "dcfs/main.cc",
      "bench/syscalls.cc"};
  EXPECT_THAT(Taken(filter, kTaken), ElementsAreArray(kTaken));
  EXPECT_THAT(Taken(filter, kLeft), IsEmpty());
}

TEST(PathFilterTest, ACharPointerMayLeaveInTheTestOfWaitexit) {
  ASSERT_OK_AND_ASSIGN(std::string filter,
                       PathFilter("char_pointer_string", "waitexit_test"));
  static constexpr std::array<std::string_view, 3> kTaken = {
      "test/qemu/waitexit_test.cc", "./test/qemu/waitexit_test.cc",
      "/x/execroot/_main/test/qemu/waitexit_test.cc"};
  static constexpr std::array<std::string_view, 5> kLeft = {
      "test/qemu/waitexit_test.h", "test/qemu/waitexit.cc",
      "test/qemu/uml_runner.cc", "dcfs/waitexit_test.cc",
      "test/qemu/guest/waitexit_test.cc"};
  EXPECT_THAT(Taken(filter, kTaken), ElementsAreArray(kTaken));
  EXPECT_THAT(Taken(filter, kLeft), IsEmpty());
}

TEST(PathFilterTest, ARawCallMayStandInTheFilesOfTheWrappers) {
  ASSERT_OK_AND_ASSIGN(std::string filter,
                       PathFilter("raw_syscall", "syscalls_extra"));
  ASSERT_OK_AND_ASSIGN(std::string query, ArgumentText("/raw_syscall.query"));
  // The filter exempts: it is the one behind `unless`.
  EXPECT_THAT(query, HasSubstr(absl::StrCat("let rawWrapperFile unless("
                                            "isExpansionInFileMatching(\"",
                                            filter, "\"))")));
  static constexpr std::array<std::string_view, 12> kTaken = {
      "bedrock/syscalls.cc",
      "bedrock/syscalls.h",
      "bedrock/syscalls_process.cc",
      "bedrock/syscalls_process.h",
      "dcfs/syscalls_flock.cc",
      "dcfs/syscalls_flock.h",
      "bedrock/testonly/syscalls_extra.cc",
      "bedrock/testonly/syscalls_extra.h",
      "tools/banned_symbols_fixture.cc",
      "./bedrock/syscalls.cc",
      "/buildbuddy-execroot/bedrock/syscalls.cc",
      "/x/execroot/_main/dcfs/syscalls_flock.h"};
  static constexpr std::array<std::string_view, 14> kLeft = {
      "bedrock/backing_syscalls.h",
      "bedrock/backing_syscalls.cc",
      "dcfs/syscalls_test.cc",
      "dcfs/syscalls_extra.cc",
      "dcfs/testonly/syscalls_extra_test.cc",
      "dcfs/testonly/files.cc",
      "test/qemu/syscalls.cc",
      "test/qemu/bedrock/syscalls.cc",
      "x/bedrock/syscalls.cc",
      "third_party/y/dcfs/syscalls_flock.h",
      "/home/u/dcfs/testonly/syscalls_extra.cc",
      "dcfs/fake_syscalls.cc",
      "tools/banned_symbols_fixture.h",
      "tools/banned_symbols.cc"};
  EXPECT_THAT(Taken(filter, kTaken), ElementsAreArray(kTaken));
  EXPECT_THAT(Taken(filter, kLeft), IsEmpty());
}

// The lint compiles each header of a target that has a source file as a
// translation unit of its own; this one uses size_t and includes nothing.
TEST(HeaderParseTest, AHeaderThatDoesNotCompileAloneIsRefused) {
  std::string output = absl::StrCat("/", kUncompilableHeader, ".parse.txt");
  ASSERT_OK_AND_ASSIGN(std::string text, ArgumentText(output));
  EXPECT_THAT(HeaderFailures(text, absl::StrCat("tools/warnings/testonly/",
                                                kUncompilableHeader)),
              ElementsAre(AllOf(
                  HasSubstr("tools/warnings/testonly/not_self_contained.h:9"),
                  HasSubstr("unknown type name 'size_t'"),
                  HasSubstr("include what the header uses"))));
}

// tools/style/query_files.h reads the matchers as clang-query does: these are
// the forms it assumes, and what the pinned clang-query bound of them.
TEST(QueryFormsTest, ClangQueryTakesTheFormsTheReaderAssumes) {
  ASSERT_OK_AND_ASSIGN(std::string output, ArgumentText("/query_forms.txt"));
  static const absl::NoDestructor<RE2> kBinds(R"re("(\w+)" binds here)re");
  absl::btree_set<std::string> bound;
  std::string_view rest = output;
  std::string name;
  while (RE2::FindAndConsume(&rest, *kBinds, &name)) {
    bound.insert(name);
  }
  EXPECT_THAT(bound, UnorderedElementsAre("l_and_m_with_leading_blanks",
                                          "trailing_comment", "two_lines",
                                          "hash_in_a_matcher",
                                          "after_the_hash_in_a_matcher",
                                          "let_with_trailing_comment"))
      << output;
}

}  // namespace
}  // namespace dcfs

// The standard library throws only on allocation failure, which this test does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  ::testing::InitGoogleTest(&argc, argv);
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  dcfs::SetTestArguments({argv_span.begin() + 1, argv_span.end()});
  return RUN_ALL_TESTS();
}
