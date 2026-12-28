// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Two test targets that run exactly the same thing in one build are the same
// verdict twice (row F4015). A group is refused unless a row of
// tools/duplicate_tests_known.txt, which only shrinks, lists it. What a test
// runs is its rule's XML in //tools:test_graph (the plain build), less its
// name, macro call, tags, size, timeout and derived lines, with its own
// binary and initramfs included and its own names masked. An attribute this
// does not know makes two targets different, never the same.
#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/types/span.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/guest_test_graph.h"
#include "tools/test_environment.h"

namespace {

using ::dcfs::GuestRule;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

using Rules = absl::btree_map<std::string, GuestRule>;
using Group = std::vector<std::string>;

bool IsRunnable(const GuestRule &rule) {
  return absl::EndsWith(rule.kind, "_test") &&
         !absl::c_linear_search(rule.tags, "manual");
}

// The attributes that are not what runs, by the start of their line.
constexpr std::string_view kNotWhatRuns[] = {
    "<string name=\"name\"",
    "<string name=\"generator_",
    "<string name=\"size\"",
    "<string name=\"timeout\"",
    "<boolean name=\"flaky\"",
    "<boolean name=\"local\"",
    "<int name=\"shard_count\"",
    "<rule-input ",
    "<rule-output ",
    "<rule ",
};

// The lists and dictionaries that are not what runs, whole.
constexpr std::string_view kScopesNotWhatRuns[] = {
    "<list name=\"tags\"",
    "<list name=\"visibility\"",
    "<dict name=\"exec_properties\"",
};

std::string Basename(std::string_view label) {
  return std::string(label.substr(label.find(':') + 1));
}

// The rules that are a test's own: its binaries and its initramfs, which a
// UML target takes from its base.
std::vector<std::string> OwnRules(const std::string &label,
                                  const Rules &rules) {
  std::vector<std::string> own = dcfs::GuestBinaries(label, rules);
  const GuestRule *initramfs = dcfs::GuestInitramfsOf(label, rules);
  std::string_view stem = label;
  if (initramfs == nullptr && absl::ConsumeSuffix(&stem, "_uml")) {
    auto base = rules.find(absl::StrCat(stem, "_initramfs"));
    if (base != rules.end()) initramfs = &base->second;
  }
  if (initramfs != nullptr) own.push_back(initramfs->name);
  return own;
}

// The names that are the test's own, in order: its own, those of its own
// rules and the files they make. Two tests made alike have the same list.
std::vector<std::string> OwnNames(const std::string &label,
                                  const Rules &rules) {
  std::vector<std::string> names = {Basename(label)};
  for (const std::string &own : OwnRules(label, rules)) {
    names.push_back(Basename(own));
    for (const std::string &out : rules.at(own).outs) {
      names.push_back(Basename(out));
    }
  }
  return names;
}

bool IsNameChar(char c) {
  return absl::ascii_isalnum(static_cast<unsigned char>(c)) || c == '_' ||
         c == '.';
}

// `text` with each of the test's own names, as a label (`:name`, not followed
// by more of a name, so not the `name.cc` that is its source), replaced by
// `:@N`, N its place in `names`.
std::string MaskNames(std::string_view text,
                      const std::vector<std::string> &names) {
  std::string out(text);
  for (size_t i = 0; i < names.size(); ++i) {
    std::string needle = absl::StrCat(":", names[i]);
    std::string masked;
    std::string_view rest = out;
    while (true) {
      size_t at = rest.find(needle);
      if (at == std::string_view::npos) break;
      size_t end = at + needle.size();
      bool whole = end == rest.size() || !IsNameChar(rest[end]);
      masked.append(rest.substr(0, at));
      masked.append(whole ? absl::StrCat(":@", i) : needle);
      rest.remove_prefix(end);
    }
    masked.append(rest);
    out = std::move(masked);
  }
  return out;
}

bool StartsWithAny(std::string_view line,
                   absl::Span<const std::string_view> prefixes) {
  return absl::c_any_of(prefixes, [line](std::string_view prefix) {
    return absl::StartsWith(line, prefix);
  });
}

// The line that ends the list or dictionary `line` opens, or "" if `line`
// opens none that is not what runs.
std::string_view EndOfScopeNotWhatRuns(std::string_view line) {
  if (!StartsWithAny(line, kScopesNotWhatRuns) || absl::EndsWith(line, "/>")) {
    return "";
  }
  return absl::StartsWith(line, "<dict") ? "</dict>" : "</list>";
}

// The lines of the rule's XML that say what it runs, the test's own names
// masked.
std::string WhatRuns(const GuestRule &rule,
                     const std::vector<std::string> &names) {
  std::string out = absl::StrCat(rule.kind, "\n");
  std::string_view skipping;
  for (std::string_view line : absl::StrSplit(rule.xml, '\n')) {
    if (!skipping.empty()) {
      if (line == skipping) skipping = "";
    } else if (!line.empty() && !StartsWithAny(line, kNotWhatRuns) &&
               !StartsWithAny(line, kScopesNotWhatRuns)) {
      absl::StrAppend(&out, MaskNames(line, names), "\n");
    } else {
      skipping = EndOfScopeNotWhatRuns(line);
    }
  }
  return out;
}

// Everything a test runs in one build, as text.
std::string KeyOf(const std::string &label, const Rules &rules) {
  std::vector<std::string> names = OwnNames(label, rules);
  std::string key = WhatRuns(rules.at(label), names);
  for (const std::string &own : OwnRules(label, rules)) {
    absl::StrAppend(&key, "own:\n", WhatRuns(rules.at(own), names));
  }
  return key;
}

// The groups of two or more runnable tests that run the same thing, each
// sorted, the groups sorted.
std::vector<Group> DuplicateGroups(const Rules &rules) {
  absl::btree_map<std::string, Group> by_key;
  for (const auto &[label, rule] : rules) {
    if (IsRunnable(rule)) by_key[KeyOf(label, rules)].push_back(label);
  }
  std::vector<Group> groups;
  for (auto &[key, group] : by_key) {
    if (group.size() > 1) groups.push_back(std::move(group));
  }
  absl::c_sort(groups);
  return groups;
}

absl::btree_set<std::string> RowMembers(std::string_view row) {
  std::vector<std::string> words = absl::StrSplit(row, ' ', absl::SkipEmpty());
  return {words.begin(), words.end()};
}

// The rows of the list: a group of labels on a line.
std::vector<absl::btree_set<std::string>> ReadRows(std::string_view text) {
  std::vector<absl::btree_set<std::string>> rows;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (!line.empty() && line.front() != '#') rows.push_back(RowMembers(line));
  }
  return rows;
}

bool Covers(const absl::btree_set<std::string> &row, const Group &group) {
  return absl::c_all_of(
      group, [&](const std::string &label) { return row.contains(label); });
}

// The refusals: each duplicate group no row covers, and each row no group is
// in. A row may name tests that are gone, so deleting one of three is not
// growth.
std::vector<std::string> Problems(
    const Rules &rules, const std::vector<absl::btree_set<std::string>> &rows) {
  std::vector<Group> groups = DuplicateGroups(rules);
  std::vector<std::string> problems;
  for (const Group &group : groups) {
    if (absl::c_any_of(rows,
                       [&](const auto &row) { return Covers(row, group); })) {
      continue;
    }
    problems.push_back(absl::StrCat(
        absl::StrJoin(group, " "),
        " run exactly the same thing: the same binary, args, data and env "
        "in one build, so each gives the verdict of the others; fix: delete "
        "all but one, with a Weakens line naming the one kept (`same "
        "binary, args, data and env: subsumed by construction`), or make "
        "them differ in what they run"));
  }
  for (const auto &row : rows) {
    if (absl::c_any_of(
            groups, [&](const Group &group) { return Covers(row, group); })) {
      continue;
    }
    problems.push_back(absl::StrCat(
        "duplicate_tests_known.txt: ", absl::StrJoin(row, " "),
        " names no group of duplicate tests any more; fix: delete the row"));
  }
  return problems;
}

// A test rule of the XML of the graph.
struct TestSpec {
  std::string label = "//t:a_test";
  std::string kind = "cc_test";
  std::vector<std::string> srcs = {"//t:a.cc"};
  std::vector<std::string> args;
  std::vector<std::string> data;
  std::vector<std::pair<std::string, std::string>> env;
  std::vector<std::string> tags;
  std::string size = "small";
  std::string timeout = "short";
};

std::string ListXml(std::string_view list, std::string_view tag,
                    const std::vector<std::string> &values) {
  std::string xml = absl::StrCat("<list name=\"", list, "\">\n");
  for (const std::string &value : values) {
    absl::StrAppend(&xml, "<", tag, " value=\"", value, "\"/>\n");
  }
  return absl::StrCat(xml, "</list>\n");
}

// `<string name="NAME" value="VALUE"/>`.
std::string StringXml(std::string_view name, std::string_view value) {
  return absl::StrCat(R"(<string name=")", name, R"(" value=")", value,
                      "\"/>\n");
}

std::string Xml(const TestSpec &spec) {
  std::string_view name = spec.label;
  name.remove_prefix(name.find(':') + 1);
  std::string xml = absl::StrCat(
      R"(<rule class=")", spec.kind, R"(" name=")", spec.label, "\">\n",
      StringXml("name", name), StringXml("generator_name", name),
      StringXml("generator_location",
                absl::StrCat("BUILD.bazel:", name.size())),
      StringXml("size", spec.size), StringXml("timeout", spec.timeout),
      ListXml("tags", "string", spec.tags), ListXml("srcs", "label", spec.srcs),
      ListXml("args", "string", spec.args), ListXml("data", "label", spec.data),
      "<dict name=\"env\">\n");
  for (const auto &[key, value] : spec.env) {
    absl::StrAppend(&xml, "<pair>\n<string value=\"", key,
                    "\"/>\n<string value=\"", value, "\"/>\n</pair>\n");
  }
  absl::StrAppend(&xml, "</dict>\n");
  for (const std::string &input : spec.data) {
    absl::StrAppend(&xml, "<rule-input name=\"", input, "\"/>\n");
  }
  return absl::StrCat(xml, "</rule>\n");
}

Rules Graph(const std::vector<TestSpec> &specs) {
  std::string xml;
  for (const TestSpec &spec : specs) absl::StrAppend(&xml, Xml(spec));
  return dcfs::ReadGuestGraph(xml);
}

TestSpec Named(std::string_view name, TestSpec spec = {}) {
  spec.label = absl::StrCat("//t:", name);
  return spec;
}

std::vector<absl::btree_set<std::string>> Rows(
    std::initializer_list<std::string_view> rows) {
  std::vector<absl::btree_set<std::string>> out;
  for (std::string_view row : rows) out.push_back(RowMembers(row));
  return out;
}

TEST(DuplicateTestsTest, TwoIdenticalTargetsAreRefusedNamingBoth) {
  Rules rules = Graph({Named("a_test"), Named("b_test")});
  EXPECT_THAT(Problems(rules, {}),
              ElementsAre(AllOf(HasSubstr("//t:a_test //t:b_test run exactly"),
                                HasSubstr("a Weakens line naming the one "
                                          "kept"))));
}

TEST(DuplicateTestsTest, AnArgDataFileEnvVarOrFilterMakesThemDifferent) {
  TestSpec base;
  base.args = {"--gtest_filter=A.*"};
  base.data = {"//t:d.txt"};
  base.env = {{"K", "1"}};
  TestSpec arg = base;
  arg.args = {"--gtest_filter=B.*"};
  TestSpec data = base;
  data.data = {"//t:e.txt"};
  TestSpec env = base;
  env.env = {{"K", "2"}};
  TestSpec env_name = base;
  env_name.env = {{"L", "1"}};
  TestSpec src = base;
  src.srcs = {"//t:b.cc"};
  TestSpec kind = base;
  kind.kind = "py_test";
  Rules rules = Graph({Named("base_test", base), Named("arg_test", arg),
                       Named("data_test", data), Named("env_test", env),
                       Named("env_name_test", env_name), Named("src_test", src),
                       Named("kind_test", kind)});
  EXPECT_THAT(DuplicateGroups(rules), IsEmpty());
}

TEST(DuplicateTestsTest, TagsSizeAndTimeoutDoNotMakeThemDifferent) {
  TestSpec other;
  other.tags = {"cpu:2"};
  other.size = "large";
  other.timeout = "long";
  Rules rules = Graph({Named("a_test"), Named("b_test", other)});
  EXPECT_THAT(DuplicateGroups(rules),
              ElementsAre(Group{"//t:a_test", "//t:b_test"}));
}

TEST(DuplicateTestsTest, AManualTestIsNotOneOfTheGroup) {
  TestSpec manual;
  manual.tags = {"manual"};
  Rules rules = Graph({Named("a_test"), Named("b_test", manual)});
  EXPECT_THAT(DuplicateGroups(rules), IsEmpty());
}

TEST(DuplicateTestsTest, ThreeIdenticalTargetsAreOneGroup) {
  Rules rules = Graph({Named("a_test"), Named("b_test"), Named("c_test")});
  EXPECT_THAT(DuplicateGroups(rules),
              ElementsAre(Group{"//t:a_test", "//t:b_test", "//t:c_test"}));
}

// A guest test: the test, its binary and its initramfs, each made for the
// name; `src` is the binary's source and `filter` the guest's gtest argument.
std::string GuestXml(std::string_view name, std::string_view src,
                     std::string_view filter) {
  std::string xml = Xml(Named(absl::StrCat(name), [&] {
    TestSpec spec;
    spec.kind = "_host_sh_test";
    spec.srcs = {"//t:run.sh"};
    spec.args = {absl::StrCat("$(rootpath :", name, "_bin)")};
    spec.data = {absl::StrCat("//t:", name, ".cpio.gz"),
                 absl::StrCat("//t:", name, "_bin")};
    return spec;
  }()));
  std::string bin = absl::StrCat("//t:", name, "_bin");
  absl::StrAppend(
      &xml, R"(<rule class="cc_binary" name=")", bin, "\">\n",
      StringXml("name", absl::StrCat(name, "_bin")),
      StringXml("generator_name", name),
      StringXml("generator_location",
                absl::StrCat("BUILD.bazel:", name.size())),
      ListXml("srcs", "label", {std::string(src)}), "</rule>\n",
      R"(<rule class="genrule" name="//t:)", name, "_initramfs\">\n",
      StringXml("name", absl::StrCat(name, "_initramfs")),
      ListXml("outs", "output", {absl::StrCat("//t:", name, ".cpio.gz")}),
      ListXml("srcs", "label", {bin}),
      StringXml("cmd", absl::StrCat("mk --unit $@ $(location :", name,
                                    "_bin) '", filter, "'")),
      "</rule>\n");
  return xml;
}

TEST(DuplicateTestsTest, GuestTestsWithTheSameBinaryAndFilterAreDuplicates) {
  Rules rules = dcfs::ReadGuestGraph(
      absl::StrCat(GuestXml("a_test", "//t:x.cc", "--gtest_filter=A.*"),
                   GuestXml("b_test", "//t:x.cc", "--gtest_filter=A.*")));
  EXPECT_THAT(DuplicateGroups(rules),
              ElementsAre(Group{"//t:a_test", "//t:b_test"}));
}

TEST(DuplicateTestsTest, AGuestFilterOrBinarySourceMakesThemDifferent) {
  Rules rules = dcfs::ReadGuestGraph(
      absl::StrCat(GuestXml("a_test", "//t:x.cc", "--gtest_filter=A.*"),
                   GuestXml("b_test", "//t:x.cc", "--gtest_filter=B.*"),
                   GuestXml("c_test", "//t:y.cc", "--gtest_filter=A.*")));
  EXPECT_THAT(DuplicateGroups(rules), IsEmpty());
}

TEST(DuplicateTestsTest, ASourceFileNamedForTheTestIsNotMasked) {
  TestSpec a;
  a.srcs = {"//t:a_test.cc"};
  TestSpec b;
  b.srcs = {"//t:b_test.cc"};
  Rules rules = Graph({Named("a_test", a), Named("b_test", b)});
  EXPECT_THAT(DuplicateGroups(rules), IsEmpty());
}

class DuplicateTestsRowTest
    : public testing::TestWithParam<bedrock::NamedInput<std::string_view>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(DuplicateTestsRowTest, CoversTheGroup) {
  Rules rules = Graph({Named("a_test"), Named("b_test")});
  EXPECT_THAT(Problems(rules, Rows({GetParam().input})), IsEmpty());
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Cases, DuplicateTestsRowTest,
                         testing::Values(
                             bedrock::NamedInput<std::string_view>{
                                 "AListedGroupPasses", "//t:a_test //t:b_test"},
                             bedrock::NamedInput<std::string_view>{
                                 "ARowStillCoversAGroupThatLostAMember",
                                 "//t:a_test //t:b_test //t:gone_test"}),
                         bedrock::CaseName());

TEST(DuplicateTestsTest, ARowNamingNoDuplicateGroupIsRefused) {
  TestSpec other;
  other.args = {"--x"};
  Rules rules = Graph({Named("a_test"), Named("b_test", other)});
  EXPECT_THAT(Problems(rules, Rows({"//t:a_test //t:b_test"})),
              ElementsAre(AllOf(HasSubstr("//t:a_test //t:b_test names no "),
                                HasSubstr("fix: delete the row"))));
}

std::string Slurp(std::string_view variable) {
  absl::StatusOr<std::string> text =
      dcfs::ReadFileToString(dcfs::RequiredVariable(variable));
  EXPECT_TRUE(text.ok()) << variable << ": " << text.status();
  return text.value_or("");
}

// The tree: the duplicate groups are the listed ones.
TEST(DuplicateTestsTest, TheTreeHasNoDuplicateTestsButTheListedOnes) {
  Rules rules = dcfs::ReadGuestGraph(Slurp("TEST_GRAPH"));
  ASSERT_GT(rules.size(), 1000u);
  EXPECT_EQ(absl::StrJoin(Problems(rules, ReadRows(Slurp("KNOWN"))), "\n"), "");
}

}  // namespace
