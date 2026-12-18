// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A rule that Bazel cannot trust the cache for (a tag that takes it out of the
// cache or the sandbox, or pins it to this machine; a hand-over of
// MODULE.bazel, through which a test reaches the tree) has a line in
// tools/cache_trust_allow.txt with a reason and a follow-up row; a line whose
// rule no longer carries the tag is stale. Reads //tools:test_graph: every
// rule that the tests reach, tests of every kind and manual ones included
// (test/qemu/manual_tests.bzl;
// //tools:test_needs_test fails on a package that does not gather its manual
// tests, //tools:test_scope_test on one that is not a test root). All its
// inputs are declared, so it is cached and runs on the remote executors.
#include "tools/cache_trust.h"

#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/guest_test_graph.h"
#include "tools/test_environment.h"

namespace {

using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;

std::string Strings(const std::string &list,
                    const std::vector<std::string> &values) {
  std::string out = absl::StrCat("<list name=\"", list, "\">\n");
  for (const std::string &value : values) {
    absl::StrAppend(&out, "<string value=\"", value, "\"/>\n");
  }
  return absl::StrCat(out, "</list>\n");
}

std::string Labels(const std::string &list,
                   const std::vector<std::string> &values) {
  std::string out = absl::StrCat("<list name=\"", list, "\">\n");
  for (const std::string &value : values) {
    absl::StrAppend(&out, "<label value=\"", value, "\"/>\n");
  }
  return absl::StrCat(out, "</list>\n");
}

struct Spec {
  std::string name;
  std::string kind = "py_test";
  std::vector<std::string> tags;
  std::vector<std::string> args;
  std::string env_value;
  std::vector<std::string> data;
  bool local = false;
};

std::string Xml(const Spec &test) {
  std::string env = test.env_value.empty()
                        ? ""
                        : absl::StrCat(
                              "<pair>\n<string value=\"ANCHOR\"/>\n<string "
                              "value=\"",
                              test.env_value, "\"/>\n</pair>\n");
  std::string srcs = test.kind == "_host_sh_test"
                         ? absl::StrCat("<list name=\"srcs\">\n<label value=\"",
                                        dcfs::kGuestRunner, "\"/>\n</list>\n")
                         : "";
  return absl::StrCat(
      "<rule class=\"", test.kind, "\" name=\"//t:", test.name, "\">\n",
      Strings("tags", test.tags), srcs, Strings("args", test.args),
      Labels("data", test.data),
      test.local ? "<boolean name=\"local\" value=\"true\"/>\n" : "",
      "<dict name=\"env\">\n", env, "</dict>\n</rule>\n");
}

// What qemu_test makes: a _host_sh_test of the runner with a modules bundle.
Spec Guest(const std::string &name) {
  return {.name = name,
          .kind = "_host_sh_test",
          .tags = {"no-sandbox"},
          .args = {"--modules"}};
}

std::vector<std::string> Check(const std::vector<Spec> &tests,
                               std::string_view allowlist,
                               const std::set<std::string> &rows = {"F1"}) {
  std::string xml;
  for (const Spec &test : tests) {
    absl::StrAppend(&xml, Xml(test));
  }
  return dcfs::CacheTrustProblems(
      dcfs::ReadGuestGraph(xml), allowlist,
      [&rows](const std::string &row) { return rows.contains(row); });
}

constexpr std::string_view kExternalLine = "external | //t:a | reads it | F1\n";

TEST(CacheTrustTest, AnUnlistedTagFailsNamingTheTestAndTheTag) {
  EXPECT_THAT(Check({{.name = "a", .tags = {"external"}}}, ""),
              ElementsAre(AllOf(HasSubstr("//t:a"), HasSubstr("external"),
                                HasSubstr("tools/cache_trust_allow.txt"))));
}

TEST(CacheTrustTest, EveryListedTagFailsUnlisted) {
  for (std::string_view tag :
       {"external", "no-sandbox", "no-remote-exec", "requires-network", "local",
        "no-cache", "no-remote-cache", "no-remote", "exclusive"}) {
    EXPECT_THAT(Check({{.name = "a", .tags = {std::string(tag)}}}, ""),
                SizeIs(1))
        << tag;
  }
}

TEST(CacheTrustTest, AnotherTagIsNotCounted) {
  EXPECT_THAT(Check({{.name = "a", .tags = {"manual", "cpu:2"}}}, ""),
              IsEmpty());
}

TEST(CacheTrustTest, AListedTagPasses) {
  EXPECT_THAT(Check({{.name = "a", .tags = {"external"}}}, kExternalLine),
              IsEmpty());
}

TEST(CacheTrustTest, ALineForATagTheTestLostIsStale) {
  EXPECT_THAT(Check({{.name = "a", .tags = {"manual"}}}, kExternalLine),
              ElementsAre(AllOf(HasSubstr("stale"), HasSubstr("//t:a"),
                                HasSubstr("external"))));
}

TEST(CacheTrustTest, ALineForATestThatIsGoneIsStale) {
  EXPECT_THAT(Check({{.name = "b"}}, kExternalLine),
              ElementsAre(AllOf(HasSubstr("stale"), HasSubstr("//t:a"),
                                HasSubstr("no longer exists"))));
}

TEST(CacheTrustTest, ARowWithoutAFileFails) {
  EXPECT_THAT(
      Check({{.name = "a", .tags = {"external"}}},
            "external | //t:a | reads it | F2\n"),
      ElementsAre("tools/cache_trust_allow.txt line `external | //t:a` "
                  "names the row F2, which has no file "
                  "docs/plan/followups/F2.tsv; fix: name a row that has "
                  "its file (ls docs/plan/followups/); a new row comes "
                  "from f-number allocate"));
}

TEST(CacheTrustTest, AnEmptyReasonFails) {
  EXPECT_THAT(Check({{.name = "a", .tags = {"external"}}},
                    "external | //t:a |  | F1\n"),
              ElementsAre(HasSubstr("reason")));
}

TEST(CacheTrustTest, AMalformedLineFails) {
  EXPECT_THAT(Check({}, "external | //t:a | reads it\n"),
              ElementsAre(HasSubstr("tag | label | reason | row")));
}

TEST(CacheTrustTest, AnUnknownTagFails) {
  EXPECT_THAT(Check({{.name = "a", .tags = {"slow"}}},
                    "slow | //t:a | reads it | F1\n"),
              ElementsAre("tools/cache_trust_allow.txt line `slow | //t:a` "
                          "names the tag slow, which is not one the list "
                          "covers; fix: use a tag the header of "
                          "tools/cache_trust_allow.txt lists"));
}

TEST(CacheTrustTest, CommentsAndBlankLinesAreSkipped) {
  EXPECT_THAT(Check({{.name = "a", .tags = {"external"}}},
                    absl::StrCat("# header\n\n", kExternalLine)),
              IsEmpty());
}

const std::string kModuleFile = "//:MODULE.bazel";

TEST(CacheTrustTest, AnyHandOverOfMODULEBazelWithoutALineFails) {
  std::string location = "$(location //:MODULE.bazel)";
  for (const Spec &spec :
       {Spec{.name = "a", .args = {absl::StrCat("anchor=", location)}},
        Spec{.name = "a", .args = {absl::StrCat("module=", location)}},
        Spec{.name = "a", .args = {location}},
        Spec{.name = "a", .env_value = location},
        Spec{.name = "a", .data = {kModuleFile}}}) {
    EXPECT_THAT(
        Check({spec}, ""),
        ElementsAre(AllOf(HasSubstr("//t:a"), HasSubstr("MODULE.bazel"),
                          HasSubstr("external"), HasSubstr("module-file"))));
  }
}

TEST(CacheTrustTest, AHandOverWithAnExternalOrModuleFileLinePasses) {
  Spec ext = {.name = "a", .tags = {"external"}, .data = {kModuleFile}};
  EXPECT_THAT(Check({ext}, kExternalLine), IsEmpty());
  Spec read = {.name = "a", .data = {kModuleFile}};
  EXPECT_THAT(
      Check({read}, "module-file | //t:a | reads only that file | F1\n"),
      IsEmpty());
}

TEST(CacheTrustTest, AModuleFileLineOfATestNotHandedTheFileIsStale) {
  EXPECT_THAT(Check({{.name = "a"}}, "module-file | //t:a | x | F1\n"),
              ElementsAre(HasSubstr("stale")));
}

TEST(CacheTrustTest, TheLockFileIsNotMODULEBazel) {
  EXPECT_THAT(Check({{.name = "a", .data = {"//:MODULE.bazel.lock"}}}, ""),
              IsEmpty());
}

TEST(CacheTrustTest, ARuleThatIsNotATestIsChecked) {
  EXPECT_THAT(
      Check({{.name = "p", .kind = "genrule", .tags = {"no-remote-exec"}}}, ""),
      ElementsAre(AllOf(HasSubstr("//t:p"), HasSubstr("no-remote-exec"))));
}

TEST(CacheTrustTest, LocalTrueIsTheLocalTag) {
  EXPECT_THAT(Check({{.name = "a", .local = true}}, ""),
              ElementsAre(AllOf(HasSubstr("//t:a"), HasSubstr("local"))));
  EXPECT_THAT(Check({{.name = "a", .tags = {"local"}, .local = true}}, ""),
              SizeIs(1));
}

constexpr std::string_view kGuestLine =
    "no-sandbox | <guest tests> | run QEMU | F1\n";

TEST(CacheTrustTest, AGuestTestPassesUnderTheGuestLine) {
  EXPECT_THAT(Check({Guest("g"), Guest("h")}, kGuestLine), IsEmpty());
}

TEST(CacheTrustTest, AGuestTestFailsWithoutTheGuestLine) {
  EXPECT_THAT(Check({Guest("g")}, ""),
              ElementsAre(AllOf(HasSubstr("guest"), HasSubstr("no-sandbox"),
                                HasSubstr("<guest tests>"))));
}

TEST(CacheTrustTest, TheGuestLineWithoutAGuestTestIsStale) {
  EXPECT_THAT(Check({{.name = "a"}}, kGuestLine),
              ElementsAre(HasSubstr("stale")));
}

TEST(CacheTrustTest, ATestThatIsNotAGuestTestNeedsItsOwnSandboxLine) {
  Spec plain = {.name = "a", .tags = {"no-sandbox"}};
  EXPECT_THAT(Check({Guest("g"), plain}, kGuestLine),
              ElementsAre(AllOf(HasSubstr("//t:a"), HasSubstr("no-sandbox"))));
  EXPECT_THAT(Check({Guest("g"), plain},
                    absl::StrCat(kGuestLine, "no-sandbox | //t:a | x | F1\n")),
              IsEmpty());
}

TEST(CacheTrustTest, AGuestTestsOwnSandboxLineIsStale) {
  EXPECT_THAT(Check({Guest("g")},
                    absl::StrCat(kGuestLine, "no-sandbox | //t:g | x | F1\n")),
              ElementsAre(AllOf(HasSubstr("stale"), HasSubstr("//t:g"))));
}

TEST(CacheTrustTest, AGuestLineOnAnotherTagIsStale) {
  EXPECT_THAT(Check({{.name = "a", .tags = {"external"}}},
                    "external | <guest tests> | x | F1\n"),
              AllOf(SizeIs(2), Contains(HasSubstr("stale"))));
}

// The tree itself.

std::string ReadFile(std::string_view variable) {
  std::optional<std::string> path = dcfs::TestVariable(variable);
  EXPECT_TRUE(path.has_value()) << variable;
  std::ifstream in(path.value_or(""));
  EXPECT_TRUE(in.is_open()) << variable;
  return {std::istreambuf_iterator<char>(in), {}};
}

TEST(CacheTrustTest, EveryTestOfTheTreeIsTrusted) {
  std::optional<std::string> followups = dcfs::TestVariable("ROW_EXAMPLE");
  if (!followups.has_value()) FAIL() << "ROW_EXAMPLE is not set";
  std::string directory = followups->substr(0, followups->rfind('/') + 1);
  auto rules = dcfs::ReadGuestGraph(ReadFile("TEST_GRAPH"));
  ASSERT_THAT(rules.size(), testing::Gt(0u));
  std::vector<std::string> problems = dcfs::CacheTrustProblems(
      rules, ReadFile("CACHE_TRUST_ALLOW"),
      [&directory](const std::string &id) {
        return std::ifstream(absl::StrCat(directory, id, ".tsv")).is_open();
      });
  EXPECT_THAT(problems, IsEmpty()) << absl::StrJoin(problems, "\n");
}

}  // namespace
