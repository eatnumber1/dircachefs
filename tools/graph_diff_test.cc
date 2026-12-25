// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Unit tests of the build-graph comparison (tools/graph_diff.h) over small
// graphs written as streamed_jsonproto in the test.
#include "tools/graph_diff.h"

#include <cstddef>
#include <limits>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "simdjson.h"
#include "tools/graph_attributes.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::_;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Pair;
using ::testing::SizeIs;

// An attribute as the query prints it.
std::string Str(const std::string &name, const std::string &value) {
  return absl::StrCat(R"({"name":")", name, R"(","type":"STRING",)",
                      R"("stringValue":")", value,
                      R"(","explicitlySpecified":true})");
}

std::string Bool(const std::string &name, bool value) {
  return absl::StrCat(R"({"name":")", name, R"(","type":"BOOLEAN",)",
                      R"("booleanValue":)", value ? "true" : "false", "}");
}

std::string Int(const std::string &name, int value) {
  return absl::StrCat(R"({"name":")", name, R"(","type":"INTEGER",)",
                      R"("intValue":)", value, "}");
}

std::string List(const std::string &name,
                 const std::vector<std::string> &values) {
  std::vector<std::string> quoted;
  quoted.reserve(values.size());
  for (const std::string &value : values) {
    quoted.push_back(absl::StrCat("\"", value, "\""));
  }
  return absl::StrCat(R"({"name":")", name, R"(","type":"STRING_LIST",)",
                      R"("stringListValue":[)", absl::StrJoin(quoted, ","),
                      "]}");
}

// An entry of a select() as the query prints it with selects unflattened.
std::string Entry(const std::string &condition,
                  const std::vector<std::string> &values) {
  std::vector<std::string> quoted;
  quoted.reserve(values.size());
  for (const std::string &value : values) {
    quoted.push_back(absl::StrCat("\"", value, "\""));
  }
  return absl::StrCat(R"({"label":")", condition, R"(","stringListValue":[)",
                      absl::StrJoin(quoted, ","),
                      R"(],"isDefaultValue":false})");
}

constexpr char kDefault[] = "//conditions:default";

// A list attribute made of `elements`, each the entries of one select() (a
// plain list in a concatenation is an element with the default entry only).
std::string Selects(const std::string &name,
                    const std::vector<std::vector<std::string>> &elements) {
  std::vector<std::string> joined;
  joined.reserve(elements.size());
  for (const std::vector<std::string> &entries : elements) {
    joined.push_back(absl::StrCat(R"({"entries":[)",
                                  absl::StrJoin(entries, ","),
                                  R"(],"hasDefaultValue":true})"));
  }
  return absl::StrCat(R"({"name":")", name,
                      R"(","type":"SELECTOR_LIST","selectorList":)",
                      R"({"type":"STRING_LIST","elements":[)",
                      absl::StrJoin(joined, ","), "]}}");
}

std::string Dict(const std::string &name,
                 const absl::btree_map<std::string, std::string> &values) {
  std::vector<std::string> pairs;
  pairs.reserve(values.size());
  for (const auto &[key, value] : values) {
    pairs.push_back(
        absl::StrCat(R"({"key":")", key, R"(","value":")", value, "\"}"));
  }
  return absl::StrCat(R"({"name":")", name, R"(","type":"STRING_DICT",)",
                      R"("stringDictValue":[)", absl::StrJoin(pairs, ","),
                      "]}");
}

// One entry of a select() of dicts: the dict under a condition.
std::string DictEntry(const std::string &condition,
                      const absl::btree_map<std::string, std::string> &values) {
  std::vector<std::string> pairs;
  pairs.reserve(values.size());
  for (const auto &[key, value] : values) {
    pairs.push_back(
        absl::StrCat(R"({"key":")", key, R"(","value":")", value, "\"}"));
  }
  return absl::StrCat(R"({"label":")", condition, R"(","stringDictValue":[)",
                      absl::StrJoin(pairs, ","), "]}");
}

// A dict attribute made of `elements`, each the entries of one select().
std::string DictSelects(const std::string &name,
                        const std::vector<std::vector<std::string>> &elements) {
  std::vector<std::string> joined;
  joined.reserve(elements.size());
  for (const std::vector<std::string> &entries : elements) {
    joined.push_back(absl::StrCat(R"({"entries":[)",
                                  absl::StrJoin(entries, ","),
                                  R"(],"hasDefaultValue":true})"));
  }
  return absl::StrCat(R"({"name":")", name,
                      R"(","type":"SELECTOR_LIST","selectorList":)",
                      R"({"type":"STRING_DICT","elements":[)",
                      absl::StrJoin(joined, ","), "]}}");
}

// A rule line of the stream.
std::string Rule(const std::string &name, const std::string &rule_class,
                 const std::vector<std::string> &attributes = {}) {
  return absl::StrCat(R"({"type":"RULE","rule":{"name":")", name,
                      R"(","ruleClass":")", rule_class, R"(","attribute":[)",
                      absl::StrJoin(attributes, ","), "]}}");
}

std::string TestRule(const std::string &name,
                     const std::vector<std::string> &attributes = {}) {
  return Rule(name, "cc_test", attributes);
}

std::string Stream(const std::vector<std::string> &lines) {
  return absl::StrCat(absl::StrJoin(lines, "\n"), "\n");
}

TestGraph Parsed(const std::vector<std::string> &lines) {
  absl::StatusOr<TestGraph> graph = ParseTestGraph(Stream(lines));
  EXPECT_THAT(graph, absl_testing::IsOk());
  return graph.ok() ? *std::move(graph) : TestGraph{};
}

// The shard counts the cases name.
constexpr int kThree = 3;
constexpr int kFour = 4;

// How deep a line may nest: the object is the first level.
constexpr size_t kDepth = 100;

// Deeper than the library itself reads.
constexpr size_t kVeryDeep = 2000;

constexpr char kRegenerate[] =
    "the graph is the output of `bazel query --noimplicit_deps "
    "--output=streamed_jsonproto \"filter('^//', deps(set(ROOTS)))\"`, one "
    "JSON object per line";

TEST(ParseTestGraph, ReadsTheRecordOfATest) {
  TestGraph graph = Parsed({TestRule(
      "//a:t",
      {Str("size", "large"), Str("timeout", "long"), Bool("flaky", true),
       Int("shard_count", kThree), List("tags", {"manual", "cpu:1"}),
       List("target_compatible_with", {"@platforms//:incompatible"}),
       Dict("exec_properties", {{"grace", "20s"}}),
       List("args", {"--a", "--a", "--b"}), Dict("env", {{"K", "v"}}),
       List("deps", {"//a:lib"})})});
  ASSERT_THAT(graph.tests, ElementsAre(Pair("//a:t", testing::_)));
  const TestRecord &record = graph.tests.at("//a:t");
  EXPECT_EQ(record.rule_class, "cc_test");
  EXPECT_EQ(record.size, "large");
  EXPECT_EQ(record.timeout, "long");
  EXPECT_TRUE(record.flaky);
  EXPECT_EQ(record.shard_count, kThree);
  EXPECT_THAT(record.tags, ElementsAre("cpu:1", "manual"));
  EXPECT_THAT(record.target_compatible_with.at(0).at(kDefault),
              ElementsAre("@platforms//:incompatible"));
  EXPECT_THAT(record.exec_properties, ElementsAre(Pair("grace", "20s")));
  EXPECT_THAT(record.deps.at(0).at(kDefault), ElementsAre("//a:lib"));
  ASSERT_THAT(record.args, SizeIs(1));
  EXPECT_THAT(record.args[0].values, ElementsAre("--a", "--a", "--b"));
  EXPECT_EQ(record.args[0].condition, kDefault);
  ASSERT_THAT(record.env, SizeIs(1));
  EXPECT_THAT(record.env[0].at(kDefault), ElementsAre(Pair("K", "v")));
}

TEST(ParseTestGraph, ReadsAnEnvSelectBranchByBranch) {
  TestGraph graph = Parsed({TestRule(
      "//a:t", {DictSelects("env", {{DictEntry("//a:cov", {{"K", "v"}}),
                                     DictEntry(kDefault, {})}})})});
  const TestRecord &record = graph.tests.at("//a:t");
  ASSERT_THAT(record.env, SizeIs(1));
  EXPECT_THAT(record.env[0].at("//a:cov"), ElementsAre(Pair("K", "v")));
  EXPECT_THAT(record.env[0].at(kDefault), IsEmpty());
}

TEST(ParseTestGraph, FillsWhatTheGraphLacksWithBazelsDefaults) {
  TestGraph graph = Parsed({TestRule("//a:bare"),
                            TestRule("//a:small", {Str("size", "small")}),
                            TestRule("//a:enormous", {Str("size", "enormous")}),
                            TestRule("//a:large", {Str("size", "large")})});
  const TestRecord &bare = graph.tests.at("//a:bare");
  EXPECT_EQ(bare.size, "medium");
  EXPECT_EQ(bare.timeout, "moderate");
  EXPECT_FALSE(bare.flaky);
  EXPECT_EQ(bare.shard_count, -1);
  EXPECT_EQ(graph.tests.at("//a:small").timeout, "short");
  EXPECT_EQ(graph.tests.at("//a:large").timeout, "long");
  EXPECT_EQ(graph.tests.at("//a:enormous").timeout, "eternal");
}

TEST(ParseTestGraph, AnAttributeWithNoValueIsTheDefault) {
  TestGraph graph = Parsed(
      {TestRule("//a:t", {R"({"name":"shard_count"})", R"({"name":"flaky"})",
                          R"({"name":"tags"})", Bool("local", false)})});
  const TestRecord &record = graph.tests.at("//a:t");
  EXPECT_EQ(record.shard_count, -1);
  EXPECT_FALSE(record.flaky);
  EXPECT_THAT(record.tags, IsEmpty());
}

TEST(ParseTestGraph, KeepsTestsAndSuitesOnly) {
  TestGraph graph = Parsed({
      R"({"type":"SOURCE_FILE","sourceFile":{"name":"//a:f.cc"}})",
      Rule("//a:bin", "cc_binary"),
      Rule("//a:t_test_bin", "_test_bin"),
      Rule("//a:py", "py_test"),
      Rule("//a:host", "_host_sh_test"),
      Rule("//a:all", "test_suite", {List("tests", {"//a:py"})}),
      "",
  });
  std::vector<std::string> labels;
  for (const auto &[label, record] : graph.tests) labels.push_back(label);
  EXPECT_THAT(labels, ElementsAre("//a:all", "//a:host", "//a:py"));
}

TEST(ParseTestGraph, RefusesALineThatIsNotAJsonObject) {
  EXPECT_THAT(ParseTestGraph(Stream({TestRule("//a:t"), "<query>"})),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       Eq(absl::StrCat("graph line 2: not a JSON object; ",
                                       kRegenerate))));
}

TEST(ParseTestGraph, ReadsTheEscapesOfAJsonString) {
  // Every escape, and \u of one, two, three and four UTF-8 bytes (the last
  // as a surrogate pair), in a label.
  TestGraph graph = Parsed(
      {TestRule(R"(//a:\"\\\/\b\f\n\r\t\u0041\u00e9\u20AC\ud83d\ude00\uFFFD)"),
       // And the same as the bytes themselves.
       TestRule("//b:\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80\xEF\xBF\xBD")});
  EXPECT_THAT(
      graph.tests,
      ElementsAre(
          Pair("//a:\"\\/"
               "\b\f\n\r\tA\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80\xEF\xBF\xBD",
               _),
          Pair("//b:\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80\xEF\xBF\xBD", _)));
}

TEST(ParseTestGraph, ReadsTheWholeOfJsonAroundARule) {
  // Spaces between the tokens, and every kind of value in a field it ignores.
  TestGraph graph = Parsed(
      {R"( { "type" : "RULE" , "other" : [ true , false , null , 0 , -25 , )"
       R"({ } , [ ] , "s" ] , "rule" : { "name" : "//a:t" , )"
       R"("ruleClass" : "cc_test" , "attribute" : [ )"
       R"({ "name" : "shard_count" , "intValue" : 4 } ] } } )"});
  EXPECT_EQ(graph.tests.at("//a:t").shard_count, kFour);
}

TEST(RefuseUnparsedLine, SaysToReportWhatIsNotTheInputsFault) {
  EXPECT_THAT(
      RefuseUnparsedLine(7, simdjson::MEMALLOC),
      StatusIs(absl::StatusCode::kInternal,
               Eq("graph line 7: simdjson failed: MEMALLOC: Error allocating "
                  "memory, we're most likely out of memory; fix: report this "
                  "to the owner "
                  "of tools/graph_diff.cc with the line number; see "
                  "docs/rules/process/test-weakening.md")));
  EXPECT_THAT(
      RefuseUnparsedLine(8, simdjson::CAPACITY),
      StatusIs(absl::StatusCode::kInternal,
               Eq("graph line 8: simdjson failed: CAPACITY: This parser can't "
                  "support "
                  "a document that big; fix: report this to the owner of "
                  "tools/graph_diff.cc with the line number; see "
                  "docs/rules/process/test-weakening.md")));
  EXPECT_THAT(RefuseUnparsedLine(10, simdjson::EMPTY),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       Eq(absl::StrCat("graph line 10: not a JSON object; ",
                                       kRegenerate))));
  EXPECT_THAT(RefuseUnparsedLine(9, simdjson::TAPE_ERROR),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       Eq(absl::StrCat("graph line 9: not a JSON object; ",
                                       kRegenerate))));
}

TEST(ParseTestGraph, RefusesALineThatIsNotWhollyOneJsonObject) {
  // Nesting of 100 levels, the object being the first, is read.
  std::string deep = absl::StrCat(R"({"a":)", std::string(kDepth - 1, '['),
                                  std::string(kDepth - 1, ']'), "}");
  EXPECT_THAT(ParseTestGraph(deep),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       Eq(absl::StrCat("graph holds no rule; ", kRegenerate))));
  for (const std::string &line :
       std::vector<std::string>{"[1]",
                                "1",
                                R"({"a":1} x)",
                                "{",
                                R"({"a"})",
                                R"({"a" 1})",
                                R"({"a":})",
                                R"({"a":)",
                                R"({"a":1)",
                                R"({"a":1,})",
                                "{1:2}",
                                R"({"a":tru})",
                                R"({"a":nul})",
                                R"({"a":fals})",
                                R"({"a":x})",
                                R"({"a":"abc})",
                                R"({"a":"\q"})",
                                R"({"a":"\)",
                                R"({"a":"\u12"})",
                                R"({"a":"\u12g4"})",
                                R"({"a":"\udc00"})",
                                R"({"a":"\ud800"})",
                                R"({"a":"\ud800\u0041"})",
                                R"({"a":"\ud800\u12g4"})",
                                R"({"a":"\ud800\ue000"})",
                                R"({"a":"\u12)",
                                R"({"a)",
                                R"({"a":[})",
                                R"({"a":[1 2]})",
                                "{\"a\":\"x\ty\"}",
                                "\xEF\xBB\xBF{\"a\":1}"}) {
    EXPECT_THAT(ParseTestGraph(Stream({TestRule("//a:t"), line})),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         Eq(absl::StrCat("graph line 2: not a JSON object; ",
                                         kRegenerate))))
        << line;
  }
}

// The text of a refusal of a line with `why`.
std::string RefusedLine(std::string_view why) {
  return absl::StrCat("graph line 1: ", why, "; ", kRegenerate);
}

TEST(ParseTestGraph, RefusesWhatItDoesNotReadAsProtobufDidNot) {
  std::string rule = R"({"rule":{"name":"//a:t","ruleClass":"cc_test")";
  std::vector<std::pair<std::string, std::string>> cases = {
      {R"({"a":1,"a":2})", "a duplicate key in an object"},
      {R"({"a":{"b":1,"b":1}})", "a duplicate key in an object"},
      {absl::StrCat(rule, R"(,"name":"//a:u"}})"),
       "a duplicate key in an object"},
      {"{\"a\":\"\xff\"}", "a string that is not valid UTF-8"},
      {"{\"a\":\"\xC0\x80\"}", "a string that is not valid UTF-8"},
      {"{\"a\":\"\xED\xA0\x80\"}", "a string that is not valid UTF-8"},
      {"{\"a\":\"\xF4\x90\x80\x80\"}", "a string that is not valid UTF-8"},
      {"{\"a\":\"\xE2\x82\"}", "a string that is not valid UTF-8"},
      {"{\"a\":\"\xC3\x41\"}", "a string that is not valid UTF-8"},
      {R"({"a":1.5})", "a number that is not an integer of 32 bits"},
      {R"({"a":-})", "a number that is not an integer of 32 bits"},
      {R"({"a":01})", "a number that is not an integer of 32 bits"},
      {R"({"a":1.})", "a number that is not an integer of 32 bits"},
      {R"({"a":1e})", "a number that is not an integer of 32 bits"},
      {R"({"a":1e+})", "a number that is not an integer of 32 bits"},
      {R"({"a":18446744073709551615})",
       "a number that is not an integer of 32 bits"},
      {R"({"a":99999999999999999999999})",
       "a number that is not an integer of 32 bits"},
      {absl::StrCat(R"({"a":)", std::string(kVeryDeep, '['),
                    std::string(kVeryDeep, ']'), "}"),
       "nested deeper than 100 levels"},
      {R"({"a":1E5})", "a number that is not an integer of 32 bits"},
      {R"({"a":2e0})", "a number that is not an integer of 32 bits"},
      {R"({"a":99999999999})", "a number that is not an integer of 32 bits"},
      {R"({"a":-2147483649})", "a number that is not an integer of 32 bits"},
      {R"({"a":1e999999})", "a number that is not an integer of 32 bits"},
      {absl::StrCat(R"({"a":)", std::string(kDepth, '['),
                    std::string(kDepth, ']'), "}"),
       "nested deeper than 100 levels"},
  };
  for (const auto &[line, why] : cases) {
    EXPECT_THAT(
        ParseTestGraph(line),
        StatusIs(absl::StatusCode::kInvalidArgument, Eq(RefusedLine(why))))
        << line;
  }
}

TEST(ParseTestGraph, IgnoresAnAttributeThatIsNotAnObject) {
  TestGraph graph = Parsed({Rule("//a:t", "cc_test", {"1", "\"x\"", "null"})});
  EXPECT_THAT(graph.tests, ElementsAre(Pair("//a:t", _)));
}

TEST(ParseTestGraph, ReadsAnIntegerOf32BitsAtItsLimits) {
  for (int count :
       {std::numeric_limits<int>::min(), 0, std::numeric_limits<int>::max()}) {
    TestGraph graph = Parsed({TestRule("//a:t", {Int("shard_count", count)})});
    EXPECT_EQ(graph.tests.at("//a:t").shard_count, count);
  }
}

TEST(ParseTestGraph, RefusesARuleThatIsNotAnObjectOrHasNoName) {
  EXPECT_THAT(ParseTestGraph(R"({"type":"RULE","rule":"x"})"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       Eq(absl::StrCat("graph line 1: its `rule` is not an "
                                       "object; ",
                                       kRegenerate))));
  EXPECT_THAT(ParseTestGraph(R"({"type":"RULE","rule":{"name":"//a:x"}})"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       Eq(absl::StrCat("graph line 1: a rule without a name "
                                       "or a ruleClass; ",
                                       kRegenerate))));
  EXPECT_THAT(ParseTestGraph(R"({"type":"RULE","rule":{"ruleClass":"x"}})"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       Eq(absl::StrCat("graph line 1: a rule without a name "
                                       "or a ruleClass; ",
                                       kRegenerate))));
}

TEST(ParseTestGraph, RefusesAGraphWithNoRule) {
  EXPECT_THAT(ParseTestGraph("\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       Eq(absl::StrCat("graph holds no rule; ", kRegenerate))));
}

std::string Filegroup(const std::string &name,
                      const std::vector<std::string> &srcs) {
  return Rule(name, "filegroup", {List("srcs", srcs)});
}

// A graph with `attribute` of a rule of `rule_class`, as a select().
absl::StatusOr<TestGraph> ParsedWithSelect(const std::string &rule_class,
                                           const std::string &attribute) {
  return ParseTestGraph(Stream({Rule(
      "//a:x", rule_class,
      {Selects(attribute, {{Entry("//a:c", {"v"}), Entry(kDefault, {})}})})}));
}

TEST(ParseTestGraph, RefusesATestAttributeItReadsWholeThatIsASelect) {
  EXPECT_THAT(
      ParsedWithSelect("cc_test", "exec_properties"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               Eq("//a:x: its exec_properties is a select(), which "
                  "tools/graph_diff.cc does not read branch by branch; fix: "
                  "take the select off exec_properties, or teach "
                  "tools/graph_diff.cc to read it; see "
                  "docs/rules/process/test-weakening.md")));
  EXPECT_THAT(
      ParsedWithSelect("cc_test", "shard_count"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               Eq("//a:x: its shard_count is a select(), which "
                  "tools/graph_diff.cc does not read branch by branch; fix: "
                  "take the select off shard_count, or teach "
                  "tools/graph_diff.cc to read it; see "
                  "docs/rules/process/test-weakening.md")));
  for (const std::string &name :
       {"size", "timeout", "flaky", "local", "exec_properties"}) {
    absl::StatusOr<TestGraph> graph = ParsedWithSelect("py_test", name);
    EXPECT_THAT(graph, StatusIs(absl::StatusCode::kInvalidArgument,
                                testing::HasSubstr(absl::StrCat(
                                    "//a:x: its ", name, " is a select()"))))
        << name;
  }
  EXPECT_THAT(ParsedWithSelect("test_suite", "size"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       testing::HasSubstr("//a:x: its size is a select()")));
}

// A graph with a test whose data reaches `plain`, a rule of `rule_class`
// whose `attribute` is a select(), through a filegroup.
absl::StatusOr<TestGraph> ParsedThroughSelect(const std::string &rule_class,
                                              const std::string &attribute) {
  return ParseTestGraph(
      Stream({Rule("//a:x", rule_class,
                   {Selects(attribute,
                            {{Entry("//a:c", {"v"}), Entry(kDefault, {})}})}),
              Filegroup("//a:fg", {"//a:x"}),
              TestRule("//a:t", {List("data", {"//a:fg"})})}));
}

TEST(ParseTestGraph, RefusesAFilegroupOrAliasASelectOfWhichATestReaches) {
  EXPECT_THAT(
      ParsedThroughSelect("filegroup", "srcs"),
      StatusIs(absl::StatusCode::kInvalidArgument,
               Eq("//a:t: its data and srcs reach //a:x, whose srcs is a "
                  "select(), which tools/graph_diff.cc does not read branch "
                  "by branch; fix: take the select off srcs of //a:x, or "
                  "teach tools/graph_diff.cc to read it; see "
                  "docs/rules/process/test-weakening.md")));
  EXPECT_THAT(ParsedThroughSelect("filegroup", "data"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       testing::HasSubstr("whose data is a select()")));
  EXPECT_THAT(ParsedThroughSelect("alias", "actual"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       testing::HasSubstr("whose actual is a select()")));
}

TEST(ParseTestGraph, IgnoresAFilegroupASelectOfWhichNoTestReaches) {
  EXPECT_THAT(ParseTestGraph(
                  Stream({Rule("//a:x", "filegroup",
                               {Selects("srcs", {{Entry("//a:c", {"v"}),
                                                  Entry(kDefault, {})}})}),
                          TestRule("//a:t", {List("data", {"//a:other"})})})),
              absl_testing::IsOk());
}

TEST(ParseTestGraph, ASelectOnAnotherAttributeOfAReachedFilegroupIsFine) {
  EXPECT_THAT(ParsedThroughSelect("filegroup", "visibility"),
              absl_testing::IsOk());
}

TEST(ParseTestGraph, ReadsTheSelectsOfTheAttributesItReadsByBranch) {
  for (const std::string &name : {"args", "data", "srcs", "tags",
                                  "target_compatible_with", "deps", "tests"}) {
    EXPECT_THAT(ParsedWithSelect("cc_test", name), absl_testing::IsOk())
        << name;
  }
  // A rule it does not keep, and an attribute it does not read, may select.
  EXPECT_THAT(ParsedWithSelect("cc_library", "srcs"), absl_testing::IsOk());
  EXPECT_THAT(ParsedWithSelect("cc_test", "linkstatic"), absl_testing::IsOk());
  EXPECT_THAT(ParsedWithSelect("cc_test", "mem"), absl_testing::IsOk());
}

TEST(DiffTestGraphs, ATestPresentInBothWithNothingChangedIsSilent) {
  TestGraph graph = Parsed({TestRule("//a:t", {Str("size", "small")})});
  EXPECT_THAT(DiffTestGraphs(graph, graph), IsEmpty());
}

TEST(DiffTestGraphs, NoSizeIsTheSameAsMedium) {
  EXPECT_THAT(
      DiffTestGraphs(Parsed({TestRule("//a:t")}),
                     Parsed({TestRule("//a:t", {Str("size", "medium")})})),
      IsEmpty());
}

TEST(DiffTestGraphs, ALabelGoneIsAFindingAndAnAddedOneIsSilent) {
  std::vector<GraphFinding> findings =
      DiffTestGraphs(Parsed({TestRule("//a:old"), TestRule("//a:kept")}),
                     Parsed({TestRule("//a:new"), TestRule("//a:kept")}));
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].label, "//a:old");
  EXPECT_EQ(findings[0].kind, GraphFindingKind::kGone);
}

// What the tip loosens against the base, as the findings' texts.
std::vector<std::string> WhatOf(const TestGraph &base, const TestGraph &tip) {
  std::vector<std::string> what;
  for (const GraphFinding &finding : DiffTestGraphs(base, tip)) {
    what.push_back(finding.what);
  }
  return what;
}

// One test with `before` as its attributes at the base and `after` at the tip.
std::vector<std::string> Change(const std::vector<std::string> &before,
                                const std::vector<std::string> &after) {
  return WhatOf(Parsed({TestRule("//a:t", before)}),
                Parsed({TestRule("//a:t", after)}));
}

TEST(DiffTestGraphs, ATagGainedFromTheWeakeningSetIsAFinding) {
  EXPECT_THAT(Change({List("tags", {"cpu:1"})},
                     {List("tags", {"cpu:1", "manual", "postsubmit"})}),
              ElementsAre("it gained the tags manual, postsubmit"));
  for (const std::string &tag :
       {"manual", "postsubmit", "flaky", "external", "local", "no-sandbox"}) {
    EXPECT_THAT(Change({}, {List("tags", {tag})}),
                ElementsAre(absl::StrCat("it gained the tags ", tag)))
        << tag;
  }
}

TEST(DiffTestGraphs, TagsThatOnlyChangeWhereOrHowATestRunsAreSilent) {
  // exclusive still runs, and cache and network policy and the machine are
  // not what the test checks (tools/cache_trust_allow.txt judges those).
  for (const std::string &tag :
       {"exclusive", "no-cache", "no-remote-cache", "no-remote",
        "requires-network", "no-remote-exec", "cpu:2"}) {
    EXPECT_THAT(Change({}, {List("tags", {tag})}), IsEmpty()) << tag;
  }
}

TEST(DiffTestGraphs, ALocalTestIsATestWithTheLocalTag) {
  EXPECT_THAT(Change({}, {Bool("local", true)}),
              ElementsAre("it gained the tags local"));
  EXPECT_THAT(Change({Bool("local", true)}, {List("tags", {"local"})}),
              IsEmpty());
}

TEST(DiffTestGraphs, OtherTagsAndTagsRemovedAreSilent) {
  EXPECT_THAT(Change({List("tags", {"manual"})}, {List("tags", {"cpu:2"})}),
              IsEmpty());
  EXPECT_THAT(Change({List("tags", {"manual", "local"})},
                     {List("tags", {"local", "cpu:2"})}),
              IsEmpty());
}

TEST(DiffTestGraphs, FlakyTurnedOnIsAFinding) {
  EXPECT_THAT(Change({Bool("flaky", false)}, {Bool("flaky", true)}),
              ElementsAre("it is flaky now"));
  EXPECT_THAT(Change({}, {Bool("flaky", true)}),
              ElementsAre("it is flaky now"));
  EXPECT_THAT(Change({Bool("flaky", true)}, {Bool("flaky", false)}), IsEmpty());
}

TEST(DiffTestGraphs, AnyTargetCompatibleWithGainedIsAFinding) {
  EXPECT_THAT(
      Change({List("target_compatible_with", {"@platforms//os:linux"})},
             {List("target_compatible_with",
                   {"@platforms//os:linux", "@platforms//:incompatible"})}),
      ElementsAre("it gained target_compatible_with "
                  "@platforms//:incompatible"));
  // The label as the real graph prints it, and one that is not incompatible:
  // a constraint a platform lacks skips the test too.
  EXPECT_THAT(Change({}, {List("target_compatible_with",
                               {"@@platforms//:incompatible"})}),
              ElementsAre("it gained target_compatible_with "
                          "@platforms//:incompatible"));
  EXPECT_THAT(
      Change({}, {List("target_compatible_with", {"@platforms//os:macos"})}),
      ElementsAre("it gained target_compatible_with "
                  "@platforms//os:macos"));
}

TEST(DiffTestGraphs, TargetCompatibleWithKeptOrLostIsSilent) {
  // The two spellings of one label are one label.
  EXPECT_THAT(
      Change({List("target_compatible_with", {"@platforms//:incompatible"})},
             {List("target_compatible_with", {"@@platforms//:incompatible"})}),
      IsEmpty());
  EXPECT_THAT(
      Change({List("target_compatible_with", {"@platforms//:incompatible"})},
             {}),
      IsEmpty());
}

TEST(DiffTestGraphs, ATargetCompatibleWithMovedToAnotherConditionIsAFinding) {
  EXPECT_THAT(
      Change({Selects("target_compatible_with",
                      {{Entry("//a:asan", {"@platforms//:incompatible"}),
                        Entry(kDefault, {})}})},
             {Selects("target_compatible_with",
                      {{Entry("//a:asan", {}),
                        Entry(kDefault, {"@platforms//:incompatible"})}})}),
      ElementsAre("it gained target_compatible_with "
                  "@platforms//:incompatible [//conditions:default]"));
}

TEST(DiffTestGraphs, ASizeRaisedIsAFindingAndOneLoweredIsSilent) {
  EXPECT_THAT(Change({Str("size", "small")}, {Str("size", "medium")}),
              ElementsAre("its size rose from small to medium"));
  EXPECT_THAT(Change({Str("size", "large"), Str("timeout", "long")},
                     {Str("size", "enormous"), Str("timeout", "long")}),
              ElementsAre("its size rose from large to enormous"));
  EXPECT_THAT(Change({}, {Str("size", "large"), Str("timeout", "moderate")}),
              ElementsAre("its size rose from medium to large"));
  EXPECT_THAT(Change({Str("size", "enormous"), Str("timeout", "eternal")},
                     {Str("size", "small"), Str("timeout", "short")}),
              IsEmpty());
}

TEST(DiffTestGraphs, ATimeoutRaisedIsAFindingAndOneLoweredIsSilent) {
  EXPECT_THAT(Change({Str("timeout", "short")}, {Str("timeout", "eternal")}),
              ElementsAre("its timeout rose from short to eternal"));
  EXPECT_THAT(Change({Str("timeout", "long")}, {Str("timeout", "moderate")}),
              IsEmpty());
}

TEST(DiffTestGraphs, ADerivedTimeoutRisesOnlyWithItsSize) {
  // Derived on both sides: the size is the cause, reported once.
  EXPECT_THAT(Change({Str("size", "small")}, {Str("size", "enormous")}),
              ElementsAre("its size rose from small to enormous"));
  // An explicit timeout dropped is a derived one, higher, with no size change.
  EXPECT_THAT(Change({Str("size", "medium"), Str("timeout", "short")},
                     {Str("size", "medium")}),
              ElementsAre("its timeout rose from short to moderate"));
  // An explicit timeout raised with the size is its own finding.
  EXPECT_THAT(Change({Str("size", "small")},
                     {Str("size", "large"), Str("timeout", "eternal")}),
              ElementsAre("its size rose from small to large",
                          "its timeout rose from short to eternal"));
}

TEST(DiffTestGraphs, ASizeBazelDoesNotKnowCountsAsTheLargest) {
  EXPECT_THAT(Change({Str("size", "enormous")}, {Str("size", "huge")}),
              ElementsAre("its size rose from enormous to huge"));
}

TEST(DiffTestGraphs, AShardCountChangedEitherWayIsAFinding) {
  EXPECT_THAT(Change({Int("shard_count", kFour)}, {Int("shard_count", 2)}),
              ElementsAre("its shard_count changed from 4 to 2"));
  EXPECT_THAT(Change({Int("shard_count", 2)}, {Int("shard_count", kFour)}),
              ElementsAre("its shard_count changed from 2 to 4"));
  EXPECT_THAT(Change({Int("shard_count", 2)}, {}),
              ElementsAre("its shard_count changed from 2 to 1"));
  EXPECT_THAT(Change({}, {Int("shard_count", kThree)}),
              ElementsAre("its shard_count changed from 1 to 3"));
  EXPECT_THAT(Change({Int("shard_count", 1)}, {Int("shard_count", kThree)}),
              ElementsAre("its shard_count changed from 1 to 3"));
  // Unset is one shard, Bazel's default.
  EXPECT_THAT(Change({}, {Int("shard_count", 1)}), IsEmpty());
  EXPECT_THAT(Change({Int("shard_count", 1)}, {}), IsEmpty());
  EXPECT_THAT(Change({Int("shard_count", -1)}, {Int("shard_count", 0)}),
              IsEmpty());
}

TEST(DiffTestGraphs, AnArgsEntryDroppedIsAFinding) {
  EXPECT_THAT(Change({List("args", {"--a", "--b", "c"})},
                     {List("args", {"--b", "--d"})}),
              ElementsAre("its args changed: dropped --a, c; added --d"));
}

TEST(DiffTestGraphs, AnyChangeOfTheArgsListIsAFinding) {
  EXPECT_THAT(
      Change({List("args", {"--a", "--b"})}, {List("args", {"--b", "--a"})}),
      ElementsAre("its args changed: reordered"));
  EXPECT_THAT(Change({List("args", {"--mem", "416", "--cpus", "2"})},
                     {List("args", {"--mem", "2", "--cpus", "416"})}),
              ElementsAre("its args changed: reordered"));
  EXPECT_THAT(Change({List("args", {"--a"})},
                     {List("args", {"--a", "--gtest_filter=-*Slow*"})}),
              ElementsAre("its args changed: added --gtest_filter=-*Slow*"));
  EXPECT_THAT(Change({}, {List("args", {"--a"})}),
              ElementsAre("its args changed: added --a"));
}

TEST(DiffTestGraphs, ADroppedCopyOfARepeatedArgsEntryIsAFinding) {
  EXPECT_THAT(Change({List("args", {"--mem", "416", "--mem", "960"})},
                     {List("args", {"--mem", "960"})}),
              ElementsAre("its args changed: dropped --mem, 416"));
  EXPECT_THAT(Change({List("args", {"--mem", "960", "--mem", "960"})},
                     {List("args", {"--mem", "960"})}),
              ElementsAre("its args changed: dropped --mem, 960"));
}

TEST(DiffTestGraphs, ManyDroppedArgsAreListedUpToAPointThenCounted) {
  EXPECT_THAT(
      Change({List("args", {"1", "2", "3", "4", "5", "6", "7"})},
             {List("args", {})}),
      ElementsAre("its args changed: dropped 1, 2, 3, 4, 5 and 2 more"));
}

TEST(DiffTestGraphs, ArgsOfASelectAreComparedBranchByBranch) {
  std::string before = Selects(
      "args", {{Entry(kDefault, {"--x"})},
               {Entry("//a:asan", {"--mem", "960"}), Entry(kDefault, {})}});
  EXPECT_THAT(Change({before}, {before}), IsEmpty());
  // A value moved from the branch to the default: flattened it was the same.
  EXPECT_THAT(Change({before},
                     {Selects("args", {{Entry(kDefault, {"--x"})},
                                       {Entry("//a:asan", {}),
                                        Entry(kDefault, {"--mem", "960"})}})}),
              ElementsAre("its args changed: [//a:asan] dropped --mem, 960 / "
                          "[//conditions:default] added --mem, 960"));
  // A condition gone: its list is now the default's. One added with the
  // default's list changes nothing.
  EXPECT_THAT(Change({before}, {Selects("args", {{Entry(kDefault, {"--x"})},
                                                 {Entry(kDefault, {})}})}),
              ElementsAre("its args changed: [//a:asan] dropped --mem, 960"));
  EXPECT_THAT(
      Change({before}, {Selects("args", {{Entry(kDefault, {"--x"})},
                                         {Entry("//a:asan", {"--mem", "960"}),
                                          Entry("//a:ubsan", {}),
                                          Entry(kDefault, {})}})}),
      IsEmpty());
}

// The args of a select() with the conditions c1 and c2, each element's own.
std::string TwoElementArgs(const std::vector<std::string> &c1,
                           const std::vector<std::string> &c2) {
  return Selects("args", {{Entry("//a:c1", c1), Entry(kDefault, {})},
                          {Entry("//a:c2", c2), Entry(kDefault, {})}});
}

TEST(DiffTestGraphs, AnEmptySelectAppendedToTheArgsIsSilent) {
  EXPECT_THAT(
      Change({List("args", {"--a"})},
             {Selects("args", {{Entry(kDefault, {"--a"})},
                               {Entry("//a:c", {}), Entry(kDefault, {})}})}),
      IsEmpty());
  // The same for a select that was already there, and for a branch that holds
  // what the default does.
  std::string before =
      Selects("args", {{Entry(kDefault, {"--x"})},
                       {Entry("//a:c", {"--m"}), Entry(kDefault, {})}});
  EXPECT_THAT(
      Change({before},
             {Selects("args", {{Entry(kDefault, {"--x"})},
                               {Entry("//a:c", {"--m"}), Entry(kDefault, {})},
                               {Entry("//a:d", {}), Entry(kDefault, {})}})}),
      IsEmpty());
  EXPECT_THAT(Change({List("args", {"--a"})},
                     {Selects("args", {{Entry("//a:c", {"--a"}),
                                        Entry(kDefault, {"--a"})}})}),
              IsEmpty());
}

TEST(DiffTestGraphs,
     AnElementInsertedEarlyInTheArgsIsOneFindingNotOnePerCondition) {
  std::string before =
      Selects("args", {{Entry(kDefault, {"--x"})},
                       {Entry("//a:c", {"--m"}), Entry(kDefault, {})}});
  EXPECT_THAT(Change({before}, {Selects("args", {{Entry(kDefault, {"--new"})},
                                                 {Entry(kDefault, {"--x"})},
                                                 {Entry("//a:c", {"--m"}),
                                                  Entry(kDefault, {})}})}),
              ElementsAre("its args changed: added --new"));
}

TEST(DiffTestGraphs, ArgsChangedInOneBranchNameThatCondition) {
  std::string before =
      Selects("args", {{Entry(kDefault, {"--x"})},
                       {Entry("//a:c", {"--m", "960"}), Entry(kDefault, {})}});
  EXPECT_THAT(Change({before}, {Selects("args", {{Entry(kDefault, {"--x"})},
                                                 {Entry("//a:c", {"--m", "20"}),
                                                  Entry(kDefault, {})}})}),
              ElementsAre("its args changed: [//a:c] dropped 960; added 20"));
}

TEST(DiffTestGraphs, ArgsOfElementsOnDifferentConditionsFallToTheirDefaults) {
  // Under c1 the first element is its c1 branch and the second its default.
  EXPECT_THAT(Change({TwoElementArgs({"a"}, {"b"})},
                     {TwoElementArgs({"a"}, {"b", "z"})}),
              ElementsAre("its args changed: [//a:c2] added z"));
  EXPECT_THAT(Change({TwoElementArgs({"a"}, {"b"})},
                     {TwoElementArgs({"a", "z"}, {"b"})}),
              ElementsAre("its args changed: [//a:c1] added z"));
  // Two conditions with the same change are one text naming both (a
  // condition with a branch of its own is not changed by the default's).
  EXPECT_THAT(Change({TwoElementArgs({"a"}, {"b"})},
                     {TwoElementArgs({"a", "z"}, {"b", "z"})}),
              ElementsAre("its args changed: [//a:c1, //a:c2] added z"));
  EXPECT_THAT(
      Change(
          {TwoElementArgs({"a"}, {"b"})},
          {Selects("args", {{Entry("//a:c1", {"a"}), Entry(kDefault, {"z"})},
                            {Entry("//a:c2", {"b"}), Entry(kDefault, {})}})}),
      ElementsAre("its args changed: [//a:c2, //conditions:default] added z"));
}

TEST(DiffTestGraphs,
     AnElementWithNoDefaultBranchGivesNothingUnderOtherConditions) {
  EXPECT_THAT(Change({List("args", {"--a"})},
                     {Selects("args", {{Entry(kDefault, {"--a"})},
                                       {Entry("//a:c", {"--m"})}})}),
              ElementsAre("its args changed: [//a:c] added --m"));
}

TEST(DiffTestGraphs, ExpectedSkipsGrownIsAFinding) {
  EXPECT_THAT(Change({List("args", {"--expected-skips=A,B"})},
                     {List("args", {"--expected-skips=A,B,C,?D"})}),
              ElementsAre("its expected skips grew by ?D, C"));
  // The entry stays, but with a name more: not an args entry dropped.
  EXPECT_THAT(Change({List("args", {"--expected-skips=", "--x"})},
                     {List("args", {"--expected-skips=Z", "--x"})}),
              ElementsAre("its expected skips grew by Z"));
}

TEST(DiffTestGraphs, ExpectedSkipsRemovedOrKeptAreSilent) {
  EXPECT_THAT(Change({List("args", {"--expected-skips=A,B", "--x"})},
                     {List("args", {"--expected-skips=A", "--x"})}),
              IsEmpty());
  EXPECT_THAT(Change({List("args", {"--expected-skips=A", "--x"})},
                     {List("args", {"--x"})}),
              IsEmpty());
  // Two entries (a select() flattened) are one set.
  EXPECT_THAT(
      Change({List("args", {"--expected-skips=A", "--expected-skips="})},
             {List("args", {"--expected-skips=", "--expected-skips=A"})}),
      IsEmpty());
}

TEST(DiffTestGraphs, ExpectedSkipsOfABranchThatHoldsTheDefaultsAreSilent) {
  EXPECT_THAT(
      Change({List("args", {"--expected-skips=A"})},
             {Selects("args", {{Entry("//a:c", {"--expected-skips=A"}),
                                Entry(kDefault, {"--expected-skips=A"})}})}),
      IsEmpty());
  EXPECT_THAT(
      Change({List("args", {"--expected-skips=A"})},
             {Selects("args", {{Entry(kDefault, {"--expected-skips=A"})},
                               {Entry("//a:c", {}), Entry(kDefault, {})}})}),
      IsEmpty());
}

TEST(DiffTestGraphs, ExpectedSkipsMovedBetweenBranchesAreGrownInTheOne) {
  // ["--expected-skips=A"] on the branch and ["--expected-skips=A,B"] by
  // default, to B on the branch too: flattened, the same.
  EXPECT_THAT(
      Change({Selects("args", {{Entry("//a:asan", {"--expected-skips=A"}),
                                Entry(kDefault, {"--expected-skips=A,B"})}})},
             {Selects("args", {{Entry("//a:asan", {"--expected-skips=A,B"}),
                                Entry(kDefault, {"--expected-skips=A,B"})}})}),
      ElementsAre("its expected skips grew by B [//a:asan]"));
  // A list concatenated with a select, the skips in the select.
  std::string concat =
      Selects("args", {{Entry(kDefault, {"--x"})},
                       {Entry("//a:asan", {"--expected-skips=A"}),
                        Entry(kDefault, {"--expected-skips="})}});
  EXPECT_THAT(Change({concat}, {concat}), IsEmpty());
}

TEST(DiffTestGraphs, AnEnvKeyAddedRemovedOrChangedIsAFinding) {
  EXPECT_THAT(Change({Dict("env", {{"A", "1"}, {"B", "2"}, {"C", "3"}})},
                     {Dict("env", {{"B", "20"}, {"C", "3"}, {"D", "4"}})}),
              ElementsAre("its env changed A (removed), "
                          "B (was 2, now 20), D (added)"));
  EXPECT_THAT(Change({Dict("env", {{"A", "1"}})},
                     {Dict("env", {{"A", "1"}, {"DCFS_SKIP_SLOW", "1"}})}),
              ElementsAre("its env changed DCFS_SKIP_SLOW (added)"));
}

std::string EnvSelect(const std::string &cov, const std::string &asan) {
  return DictSelects(
      "env",
      {{DictEntry("//a:cov", {{"K", cov}}),
        DictEntry("//a:asan",
                  asan.empty()
                      ? absl::btree_map<std::string, std::string>{}
                      : absl::btree_map<std::string, std::string>{{"L", asan}}),
        DictEntry(kDefault, {})}});
}

TEST(DiffTestGraphs, AnEnvSelectThatDidNotChangeIsSilent) {
  EXPECT_THAT(Change({EnvSelect("1", "")}, {EnvSelect("1", "")}), IsEmpty());
}

TEST(DiffTestGraphs, AnEnvValueChangedUnderOneConditionNamesIt) {
  EXPECT_THAT(Change({EnvSelect("1", "")}, {EnvSelect("2", "")}),
              ElementsAre("its env changed K (was 1, now 2) [//a:cov]"));
}

TEST(DiffTestGraphs, AnEnvKeyAddedUnderOneConditionNamesIt) {
  EXPECT_THAT(Change({EnvSelect("1", "")}, {EnvSelect("1", "x")}),
              ElementsAre("its env changed L (added) [//a:asan]"));
  EXPECT_THAT(Change({EnvSelect("1", "x")}, {EnvSelect("1", "")}),
              ElementsAre("its env changed L (removed) [//a:asan]"));
}

TEST(DiffTestGraphs, ALaterEnvElementOverridesAnEarlierOnesKey) {
  // `{K: a} | select(...)`: under //a:cov the select's K wins, else the
  // plain dict's.
  auto env = [](const std::string &plain, const std::string &cov) {
    return DictSelects(
        "env", {{DictEntry(kDefault, {{"K", plain}})},
                {DictEntry("//a:cov", {{"K", cov}}), DictEntry(kDefault, {})}});
  };
  EXPECT_THAT(Change({env("a", "b")}, {env("a", "c")}),
              ElementsAre("its env changed K (was b, now c) [//a:cov]"));
  EXPECT_THAT(Change({env("a", "b")}, {env("z", "b")}),
              ElementsAre("its env changed K (was a, now z) [//conditions:"
                          "default]"));
}

TEST(DiffTestGraphs, AnEnvChangeUnderEveryConditionIsToldUnderTheDefault) {
  EXPECT_THAT(
      Change({DictSelects("env", {{DictEntry("//a:cov", {{"K", "1"}}),
                                   DictEntry(kDefault, {{"K", "1"}})}})},
             {DictSelects("env", {{DictEntry("//a:cov", {{"K", "2"}}),
                                   DictEntry(kDefault, {{"K", "2"}})}})}),
      ElementsAre("its env changed K (was 1, now 2) [//conditions:default]"));
}

TEST(DiffTestGraphs, AnEnvRestructuredToTheSameDictsIsSilent) {
  EXPECT_THAT(
      Change({DictSelects("env", {{DictEntry("//a:cov", {{"K", "1"}}),
                                   DictEntry(kDefault, {{"K", "1"}})}})},
             {DictSelects("env", {{DictEntry(kDefault, {{"K", "1"}})}})}),
      IsEmpty());
}

TEST(DiffTestGraphs, AnEnvSelectWithNoDefaultGivesNothingWhereNoneHolds) {
  EXPECT_THAT(
      Change({Dict("env", {{"K", "1"}})},
             {DictSelects("env", {{DictEntry("//a:cov", {{"K", "1"}})}})}),
      ElementsAre("its env changed K (removed) [//conditions:default]"));
}

TEST(DiffTestGraphs, AnEnvOfTooManyCombinationsThatChangedIsAFinding) {
  constexpr int kSelects = 8;
  auto env = [](const std::string &value) {
    std::vector<std::vector<std::string>> elements(kSelects);
    for (size_t i = 0; i < kSelects; ++i) {
      elements[i] = {DictEntry(absl::StrCat("//a:c", i, "x"), {{"K", value}}),
                     DictEntry(absl::StrCat("//a:c", i, "y"), {}),
                     DictEntry(kDefault, {})};
    }
    return DictSelects("env", elements);
  };
  EXPECT_THAT(Change({env("1")}, {env("2")}),
              ElementsAre("its env has 6561 combinations of its select()s, "
                          "more than the 4096 it can compare"));
  EXPECT_THAT(Change({env("1")}, {env("1")}), IsEmpty());
}

TEST(DiffTestGraphs, AnExecPropertyRemovedOrChangedIsAFinding) {
  EXPECT_THAT(Change({Dict("exec_properties", {{"grace", "20s"}})},
                     {Dict("exec_properties", {{"grace", "5s"}})}),
              ElementsAre("its exec_properties lost or changed grace (was "
                          "20s, now 5s)"));
  EXPECT_THAT(Change({Dict("exec_properties", {{"grace", "20s"}})}, {}),
              ElementsAre("its exec_properties lost or changed grace "
                          "(removed)"));
}

TEST(DiffTestGraphs, AFileDroppedFromAFilegroupIsAFindingOnEveryUser) {
  std::vector<GraphFinding> findings = DiffTestGraphs(
      Parsed({Filegroup("//a:fg", {"//a:x", "//a:y"}),
              TestRule("//a:one", {List("data", {"//a:fg"})}),
              TestRule("//a:two", {List("srcs", {"//a:fg"})}),
              TestRule("//a:other", {List("data", {"//a:z"})})}),
      Parsed({Filegroup("//a:fg", {"//a:x"}),
              TestRule("//a:one", {List("data", {"//a:fg"})}),
              TestRule("//a:two", {List("srcs", {"//a:fg"})}),
              TestRule("//a:other", {List("data", {"//a:z"})})}));
  ASSERT_EQ(findings.size(), 2);
  EXPECT_EQ(findings[0].label, "//a:one");
  EXPECT_EQ(findings[0].what,
            "it dropped the files //a:y from its data and "
            "srcs");
  EXPECT_EQ(findings[1].label, "//a:two");
  EXPECT_EQ(findings[1].kind, GraphFindingKind::kFiles);
}

TEST(DiffTestGraphs, DeletingATestLeavesTheTestsThatShareItsFilesSilent) {
  // The deleted test took files nothing else does, and one filegroup that
  // another test takes as well: the other test's files are the same.
  std::vector<GraphFinding> findings = DiffTestGraphs(
      Parsed({Filegroup("//a:fg", {"//a:x"}),
              TestRule("//a:gone", {List("data", {"//a:fg", "//a:own"})}),
              TestRule("//a:meta", {List("data", {"//a:fg"})})}),
      Parsed({Filegroup("//a:fg", {"//a:x"}),
              TestRule("//a:meta", {List("data", {"//a:fg"})})}));
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].label, "//a:gone");
}

TEST(DiffTestGraphs, FilesAddedOrMovedBetweenFilegroupsAreSilent) {
  EXPECT_THAT(
      DiffTestGraphs(
          Parsed({Filegroup("//a:one", {"//a:x"}),
                  TestRule("//a:t", {List("data", {"//a:one", "//a:y"})})}),
          Parsed({Filegroup("//a:one", {}), Filegroup("//a:two", {"//a:x"}),
                  TestRule("//a:t", {List("data", {"//a:one", "//a:two",
                                                   "//a:y", "//a:new"})})})),
      IsEmpty());
}

TEST(DiffTestGraphs, FilegroupsAndAliasesAreFlattenedAndCyclesEnd) {
  TestGraph graph = Parsed(
      {Filegroup("//a:outer", {"//a:inner", "//a:f"}),
       Filegroup("//a:inner", {"//a:g", "//a:outer"}),
       Rule("//a:alias", "alias", {Str("actual", "//a:inner")}),
       Rule("//a:library", "cc_library", {List("srcs", {"//a:l.cc"})}),
       TestRule("//a:t",
                {List("data", {"//a:outer", "//a:alias", "//a:library"})})});
  EXPECT_THAT(graph.tests.at("//a:t").files.at(0).at(kDefault),
              ElementsAre("//a:f", "//a:g", "//a:library"));
}

TEST(DiffTestGraphs, ALibraryTheTestTakesStaysALabelNotItsFiles) {
  EXPECT_THAT(
      DiffTestGraphs(
          Parsed({Rule("//a:lib", "cc_library", {List("srcs", {"//a:l.cc"})}),
                  TestRule("//a:t", {List("data", {"//a:lib"})})}),
          Parsed({Rule("//a:lib", "cc_library", {List("srcs", {})}),
                  TestRule("//a:t", {List("data", {"//a:lib"})})})),
      IsEmpty());
}

TEST(DiffTestGraphs, AFileMovedOffAConditionsBranchOfDataIsAFinding) {
  // x was under the cov branch and is under the default now: under cov it is
  // gone.
  EXPECT_THAT(
      Change({Selects("data",
                      {{Entry("//a:cov", {"//a:x"}), Entry(kDefault, {})}})},
             {Selects("data",
                      {{Entry("//a:cov", {}), Entry(kDefault, {"//a:x"})}})}),
      ElementsAre("it dropped the files //a:x [//a:cov] from its data and "
                  "srcs"));
}

TEST(DiffTestGraphs, AFileMovedOffTheDefaultBranchOfDataIsAFinding) {
  // The other way: x was the default's and is under cov only now, so it is
  // gone from every other platform: the default's condition is named.
  EXPECT_THAT(
      Change({Selects("data",
                      {{Entry("//a:cov", {}), Entry(kDefault, {"//a:x"})}})},
             {Selects("data",
                      {{Entry("//a:cov", {"//a:x"}), Entry(kDefault, {})}})}),
      ElementsAre("it dropped the files //a:x [//conditions:default] from its "
                  "data and srcs"));
  // A file added under a condition, and one kept there, are silent.
  EXPECT_THAT(Change({Selects("data", {{Entry("//a:cov", {"//a:x"}),
                                        Entry(kDefault, {})}})},
                     {Selects("data", {{Entry("//a:cov", {"//a:x", "//a:y"}),
                                        Entry(kDefault, {})}})}),
              IsEmpty());
}

TEST(DiffTestGraphs, ABranchDroppedThatTheDefaultHoldsIsSilent) {
  // Under the dropped condition the effective value is the default's, and it
  // is the same: data, srcs and deps alike.
  for (const std::string &name : {"data", "srcs", "deps"}) {
    EXPECT_THAT(Change({Selects(name, {{Entry("//a:cov", {"//a:x"}),
                                        Entry(kDefault, {"//a:x"})}})},
                       {Selects(name, {{Entry(kDefault, {"//a:x"})}})}),
                IsEmpty())
        << name;
  }
}

TEST(DiffTestGraphs, ABranchDroppedThatTheDefaultLacksIsAFindingNamingIt) {
  EXPECT_THAT(
      Change({Selects("srcs",
                      {{Entry("//a:cov", {"//a:x"}), Entry(kDefault, {})}})},
             {Selects("srcs", {{Entry(kDefault, {})}})}),
      ElementsAre("it dropped the files //a:x [//a:cov] from its data and "
                  "srcs"));
  EXPECT_THAT(
      Change({Selects("deps",
                      {{Entry("//a:cov", {"//a:x"}),
                        Entry("//a:asan", {"//a:x"}), Entry(kDefault, {})}})},
             {Selects("deps", {{Entry(kDefault, {})}})}),
      ElementsAre("it dropped the deps //a:x [//a:asan, //a:cov] from its "
                  "deps"));
}

TEST(DiffTestGraphs, DeletingTheAsanBranchOfAConstraintSelectIsAFinding) {
  // The shape of //dcfs:asan_runtime_test_bin: skipped everywhere now.
  EXPECT_THAT(
      Change({Selects("target_compatible_with",
                      {{Entry("//a:asan", {}),
                        Entry(kDefault, {"@platforms//:incompatible"})}})},
             {Selects("target_compatible_with",
                      {{Entry(kDefault, {"@platforms//:incompatible"})}})}),
      ElementsAre("it gained target_compatible_with "
                  "@platforms//:incompatible [//a:asan]"));
}

TEST(DiffTestGraphs, DataMovedIntoASelectThatLacksItUnderAConditionIsAFinding) {
  EXPECT_THAT(
      Change({List("data", {"//a:x"})},
             {Selects("data",
                      {{Entry("//a:asan", {}), Entry(kDefault, {"//a:x"})}})}),
      ElementsAre("it dropped the files //a:x [//a:asan] from its data and "
                  "srcs"));
}

constexpr char kIncompatible[] = "@platforms//:incompatible";

TEST(DiffTestGraphs, AConstraintGainedOnlyWhenTwoSelectsBothMatchIsAFinding) {
  // Under asan alone, and under cov alone, both sides read the same; under
  // both at once the base runs and the tip is skipped.
  EXPECT_THAT(
      Change(
          {Selects("target_compatible_with",
                   {{Entry("//a:asan", {}), Entry(kDefault, {})},
                    {Entry("//a:cov", {}), Entry(kDefault, {kIncompatible})}})},
          {Selects(
              "target_compatible_with",
              {{Entry("//a:asan", {kIncompatible}), Entry(kDefault, {})},
               {Entry("//a:cov", {}), Entry(kDefault, {kIncompatible})}})}),
      ElementsAre("it gained target_compatible_with "
                  "@platforms//:incompatible [//a:asan and //a:cov]"));
}

TEST(DiffTestGraphs, AFileLostOnlyWhenTwoSelectsBothMatchIsAFinding) {
  EXPECT_THAT(
      Change({Selects(
                 "data",
                 {{Entry("//a:asan", {"//a:x"}), Entry(kDefault, {"//a:x"})},
                  {Entry("//a:cov", {"//a:x"}), Entry(kDefault, {"//a:x"})}})},
             {Selects("data",
                      {{Entry("//a:asan", {}), Entry(kDefault, {"//a:x"})},
                       {Entry("//a:cov", {}), Entry(kDefault, {"//a:x"})}})}),
      ElementsAre("it dropped the files //a:x [//a:asan and //a:cov] from "
                  "its data and srcs"));
}

TEST(DiffTestGraphs, AChangeUnderOneConditionIsOneFindingNotOnePerCombination) {
  EXPECT_THAT(
      Change(
          {Selects("data", {{Entry("//a:asan", {"//a:x"}), Entry(kDefault, {})},
                            {Entry("//a:cov", {}), Entry(kDefault, {})}})},
          {Selects("data", {{Entry("//a:asan", {}), Entry(kDefault, {})},
                            {Entry("//a:cov", {}), Entry(kDefault, {})}})}),
      ElementsAre("it dropped the files //a:x [//a:asan] from its data and "
                  "srcs"));
}

TEST(DiffTestGraphs, SelectsThatShareAConditionNeverHoldTwoOfOneSelectAtOnce) {
  // {asan} and {asan, cov}: the combination of asan and cov chosen from the
  // first and second is one the second select cannot have.
  std::string both = Selects(
      "data", {{Entry("//a:asan", {"//a:x"}), Entry(kDefault, {"//a:x"})},
               {Entry("//a:asan", {"//a:x"}), Entry("//a:cov", {"//a:x"}),
                Entry(kDefault, {"//a:x"})}});
  std::string other = Selects(
      "data", {{Entry("//a:asan", {"//a:x"}), Entry(kDefault, {"//a:x"})},
               {Entry("//a:asan", {"//a:x"}), Entry("//a:cov", {"//a:x"}),
                Entry(kDefault, {"//a:x", "//a:y"})}});
  EXPECT_THAT(Change({both}, {other}), IsEmpty());
}

// A known limit, not a wanted answer: the conditions of one select are taken
// as mutually exclusive, but //a:b refines //a:a (one config_setting that
// holds whenever the other does, as coverage_asan_build refines asan_build),
// and then Bazel picks the most specific. Here //a:x is lost from the first
// element's //a:a branch; the second element gives it under //a:a, which
// hides the loss, yet when both hold it gives nothing. The right answer is a
// finding "dropped the files //a:x [//a:a and //a:b]"; today there is none.
TEST(DiffTestGraphs,
     ALimitTwoConditionsOfOneSelectThatHoldTogetherAreNotCompared) {
  std::vector<std::string> second = {Entry("//a:a", {"//a:x"}),
                                     Entry("//a:b", {}), Entry(kDefault, {})};
  EXPECT_THAT(
      Change({Selects("data", {{Entry("//a:a", {"//a:x"}), Entry(kDefault, {})},
                               second})},
             {Selects("data",
                      {{Entry("//a:a", {}), Entry(kDefault, {})}, second})}),
      IsEmpty());
}

TEST(DiffTestGraphs, ASelectWithNoDefaultGivesNothingWhereNoConditionHolds) {
  EXPECT_THAT(
      Change({List("data", {"//a:x"})},
             {Selects("data", {{Entry("//a:c", {"//a:x"})}})}),
      ElementsAre("it dropped the files //a:x [//conditions:default] from "
                  "its data and srcs"));
}

// An attribute of eight selects of two conditions of their own: 3^8 ways.
// With `lacking`, the first select's first branch lacks the file //a:x that
// the other side holds.
std::string ManySelects(const std::string &name, bool lacking = false) {
  constexpr int kSelects = 8;
  std::vector<std::vector<std::string>> elements(kSelects);
  for (size_t i = 0; i < kSelects; ++i) {
    elements[i] = {Entry(absl::StrCat("//a:c", i, "x"),
                         i == 0 && !lacking ? std::vector<std::string>{"//a:x"}
                                            : std::vector<std::string>{}),
                   Entry(absl::StrCat("//a:c", i, "y"), {}),
                   Entry(kDefault, {})};
  }
  return Selects(name, elements);
}

TEST(DiffTestGraphs, TooManyCombinationsOfSelectsIsAFindingNotATruncation) {
  for (const std::string &name : {"target_compatible_with", "data", "deps"}) {
    EXPECT_THAT(Change({ManySelects(name)}, {ManySelects(name, true)}),
                ElementsAre(absl::StrCat(
                    "its ", name == "data" ? "data and srcs" : name,
                    " has 6561 combinations of its select()s, "
                    "more than the 4096 it can compare")))
        << name;
  }
}

TEST(DiffTestGraphs, ManySelectsThatDidNotChangeAreNoFinding) {
  for (const std::string &name : {"target_compatible_with", "data", "deps"}) {
    EXPECT_THAT(Change({ManySelects(name)}, {ManySelects(name)}), IsEmpty())
        << name;
  }
}

TEST(DiffTestGraphs, ATargetCompatibleWithGainedUnderOneConditionOnly) {
  EXPECT_THAT(
      Change({Selects("target_compatible_with", {{Entry(kDefault, {})}})},
             {Selects("target_compatible_with",
                      {{Entry("//a:asan", {"@platforms//:incompatible"}),
                        Entry(kDefault, {})}})}),
      ElementsAre("it gained target_compatible_with "
                  "@platforms//:incompatible [//a:asan]"));
  // A branch added that holds what the default does is no change.
  EXPECT_THAT(Change({Selects("target_compatible_with",
                              {{Entry(kDefault, {"@platforms//os:linux"})}})},
                     {Selects("target_compatible_with",
                              {{Entry("//a:asan", {"@platforms//os:linux"}),
                                Entry(kDefault, {"@platforms//os:linux"})}})}),
              IsEmpty());
}

TEST(DiffTestGraphs, AFileDroppedFromDataOrSrcsDirectlyIsAFinding) {
  EXPECT_THAT(Change({List("data", {"//a:x", "//a:y"}), List("srcs", {"t.cc"})},
                     {List("data", {"//a:y"}), List("srcs", {})}),
              ElementsAre("it dropped the files //a:x, t.cc from its data "
                          "and srcs"));
}

TEST(DiffTestGraphs, AMemberDroppedFromASuiteIsAFinding) {
  std::vector<GraphFinding> findings = DiffTestGraphs(
      Parsed({TestRule("//a:t"), TestRule("//a:u"),
              Rule("//a:s", "test_suite",
                   {List("tests", {"//a:t"}),
                    List("$implicit_tests", {"//a:u"})})}),
      Parsed({TestRule("//a:t"), TestRule("//a:u"),
              Rule("//a:s", "test_suite",
                   {List("tests", {}), List("$implicit_tests", {})})}));
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].label, "//a:s");
  EXPECT_EQ(findings[0].kind, GraphFindingKind::kMembers);
  EXPECT_EQ(findings[0].what,
            "it dropped the members //a:t, //a:u from its tests");
}

TEST(DiffTestGraphs, AMemberGoneWithItsTestIsOnlyThatTestsFinding) {
  std::vector<GraphFinding> findings = DiffTestGraphs(
      Parsed({TestRule("//a:t"),
              Rule("//a:s", "test_suite", {List("tests", {"//a:t"})})}),
      Parsed({Rule("//a:s", "test_suite", {List("tests", {})})}));
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].label, "//a:t");
}

std::string Suite(const std::vector<std::string> &tests,
                  const std::vector<std::string> &implicit,
                  const std::vector<std::string> &tags = {}) {
  return Rule("//a:s", "test_suite",
              {List("tests", tests), List("$implicit_tests", implicit),
               List("tags", tags)});
}

TEST(DiffTestGraphs, AnImplicitMemberGoneWithItsTestIsOnlyThatTestsFinding) {
  // A suite with no `tests` that loses the test the package deleted, as the
  // pynfs shards' suite did when they were renamed (no member the tip has).
  std::vector<GraphFinding> findings =
      DiffTestGraphs(Parsed({TestRule("//a:t"), Suite({}, {"//a:t"})}),
                     Parsed({Suite({}, {})}));
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].label, "//a:t");
}

TEST(DiffTestGraphs, AMemberOutOfAnImplicitSuiteByAGainedTagIsTheTestsFinding) {
  // A suite with no `tests` holds a package's tests but the manual ones.
  std::vector<GraphFinding> findings = DiffTestGraphs(
      Parsed({TestRule("//a:t"), Suite({}, {"//a:t"})}),
      Parsed({TestRule("//a:t", {List("tags", {"manual"})}), Suite({}, {})}));
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].label, "//a:t");
  EXPECT_EQ(findings[0].kind, GraphFindingKind::kTag);
}

// A suite that filters on `suite_tags` over one test, whose tags are `before`
// at the base and `after` at the tip; the suite lists the test as implicit.
std::vector<GraphFinding> Filtered(const std::vector<std::string> &suite_tags,
                                   const std::vector<std::string> &before,
                                   const std::vector<std::string> &after) {
  return DiffTestGraphs(Parsed({TestRule("//a:t", {List("tags", before)}),
                                Suite({}, {"//a:t"}, suite_tags)}),
                        Parsed({TestRule("//a:t", {List("tags", after)}),
                                Suite({}, {"//a:t"}, suite_tags)}));
}

TEST(DiffTestGraphs, AMemberThatLosesATagTheSuiteFiltersOnLeavesTheSuite) {
  std::vector<GraphFinding> findings = Filtered({"fast"}, {"fast"}, {});
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].label, "//a:s");
  EXPECT_EQ(findings[0].kind, GraphFindingKind::kMembers);
  EXPECT_EQ(findings[0].what,
            "it leaves out the members //a:t, which no longer carry its "
            "tags");
}

TEST(DiffTestGraphs, AMemberThatGainsATagTheSuiteExcludesLeavesTheSuite) {
  std::vector<GraphFinding> findings = Filtered({"-slow"}, {}, {"slow"});
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].label, "//a:s");
  EXPECT_EQ(findings[0].kind, GraphFindingKind::kMembers);
}

TEST(DiffTestGraphs, AMemberStillTakenInByTheSuiteTagsIsSilent) {
  EXPECT_THAT(Filtered({"fast", "-slow"}, {"fast"}, {"fast", "cpu:1"}),
              IsEmpty());
  // Excluded at the base too, and taken in at the tip.
  EXPECT_THAT(Filtered({"fast"}, {}, {"fast"}), IsEmpty());
  EXPECT_THAT(Filtered({"-slow"}, {"slow"}, {}), IsEmpty());
}

TEST(DiffTestGraphs, AMemberLeftOutByAGainedWeakeningTagIsOnlyTheTestsFinding) {
  std::vector<GraphFinding> findings =
      Filtered({"-external"}, {}, {"external"});
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].label, "//a:t");
  EXPECT_EQ(findings[0].kind, GraphFindingKind::kTag);
  // Every suite leaves a manual test out unless it names manual.
  findings = Filtered({"fast"}, {"fast"}, {"fast", "manual"});
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].label, "//a:t");
  // Naming manual does not take in an implicit manual test: still the test.
  findings = Filtered({"manual"}, {}, {"manual"});
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].label, "//a:t");
}

TEST(DiffTestGraphs, AMemberTheTagFilterCannotJudgeIsSilent) {
  // Added to the suite at the tip, though its tags fail the filter.
  EXPECT_THAT(DiffTestGraphs(
                  Parsed({TestRule("//a:t"), Suite({}, {}, {"fast"})}),
                  Parsed({TestRule("//a:t"), Suite({}, {"//a:t"}, {"fast"})})),
              IsEmpty());
  // A label of the suites that no rule of the base graph is.
  EXPECT_THAT(DiffTestGraphs(Parsed({Suite({}, {"//a:ghost"}, {"fast"})}),
                             Parsed({Suite({}, {"//a:ghost"}, {"fast"})})),
              IsEmpty());
  // A test the tip graph no longer has is its own finding, and one only.
  std::vector<GraphFinding> findings =
      DiffTestGraphs(Parsed({TestRule("//a:t", {List("tags", {"fast"})}),
                             Suite({}, {"//a:t"}, {"fast"})}),
                     Parsed({Suite({}, {"//a:t"}, {"fast"})}));
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].label, "//a:t");
}

TEST(DiffTestGraphs, AnExplicitMemberIsFilteredByTheSuiteTagsToo) {
  std::vector<GraphFinding> findings = DiffTestGraphs(
      Parsed({TestRule("//a:t"), Suite({"//a:t"}, {"//a:t"}, {"-slow"})}),
      Parsed({TestRule("//a:t", {List("tags", {"slow"})}),
              Suite({"//a:t"}, {"//a:t"}, {"-slow"})}));
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].label, "//a:s");
  EXPECT_EQ(findings[0].kind, GraphFindingKind::kMembers);
}

TEST(DiffTestGraphs, ASuiteListedInTheTestsIsNotFilteredByTheTags) {
  EXPECT_THAT(
      DiffTestGraphs(
          Parsed({Rule("//a:inner", "test_suite", {List("tags", {"x"})}),
                  Suite({"//a:inner"}, {"//a:inner"}, {"x"})}),
          Parsed({Rule("//a:inner", "test_suite", {List("tags", {})}),
                  Suite({"//a:inner"}, {"//a:inner"}, {"x"})})),
      IsEmpty());
}

TEST(DiffTestGraphs, ASuiteTagWithAPlusIsTheTagAndPositiveTagsNeedAll) {
  EXPECT_THAT(Filtered({"+fast"}, {"fast"}, {}), SizeIs(1));
  EXPECT_THAT(Filtered({"+fast"}, {"fast"}, {"fast"}), IsEmpty());
  EXPECT_THAT(Filtered({"fast", "big"}, {"fast", "big"}, {"fast"}), SizeIs(1));
  EXPECT_THAT(Filtered({"fast", "big"}, {"fast"}, {"fast", "big"}), IsEmpty());
}

// As Filtered, for a member whose size is `before` and then `after`.
std::vector<GraphFinding> FilteredBySize(
    const std::vector<std::string> &suite_tags, const std::string &before,
    const std::string &after) {
  return DiffTestGraphs(Parsed({TestRule("//a:t", {Str("size", before)}),
                                Suite({}, {"//a:t"}, suite_tags)}),
                        Parsed({TestRule("//a:t", {Str("size", after)}),
                                Suite({}, {"//a:t"}, suite_tags)}));
}

TEST(DiffTestGraphs, ASizeIsATagForTheSuiteFilter) {
  // Lowered out of what the suite takes: the suite's finding.
  std::vector<GraphFinding> findings =
      FilteredBySize({"large"}, "large", "medium");
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].label, "//a:s");
  EXPECT_EQ(FilteredBySize({"-medium"}, "large", "medium").size(), 1);
  // Taken in, or out at the base too: silent.
  EXPECT_THAT(FilteredBySize({"-large"}, "large", "medium"), IsEmpty());
  EXPECT_THAT(FilteredBySize({"large"}, "medium", "small"), IsEmpty());
}

TEST(DiffTestGraphs, ASizeRaisedOutOfASuiteIsOnlyTheTestsFinding) {
  for (const auto &[suite_tag, before, after] :
       {std::tuple<std::string, std::string, std::string>{"-large", "medium",
                                                          "large"},
        {"small", "small", "medium"}}) {
    std::vector<GraphFinding> findings =
        FilteredBySize({suite_tag}, before, after);
    ASSERT_EQ(findings.size(), 1) << suite_tag;
    EXPECT_EQ(findings[0].label, "//a:t");
    EXPECT_EQ(findings[0].kind, GraphFindingKind::kSize);
  }
}

TEST(DiffTestGraphs, ABareManualSuiteTagIsNotAFilterAndPlusManualIs) {
  // Bazel skips a bare manual: it is a property of the suite, not a filter.
  std::vector<GraphFinding> findings =
      Filtered({"manual", "-slow"}, {}, {"slow"});
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].label, "//a:s");
  EXPECT_EQ(findings[0].kind, GraphFindingKind::kMembers);
  // `+manual` requires the tag of a test listed in `tests`.
  findings = DiffTestGraphs(
      Parsed({TestRule("//a:t", {List("tags", {"manual"})}),
              Suite({"//a:t"}, {"//a:t"}, {"+manual"})}),
      Parsed({TestRule("//a:t"), Suite({"//a:t"}, {"//a:t"}, {"+manual"})}));
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].label, "//a:s");
}

TEST(DiffTestGraphs, TheLocalAttributeIsNotATagOfTheSuiteFilter) {
  // Bazel reads a suite's filter from the tags and the size only.
  EXPECT_THAT(DiffTestGraphs(Parsed({TestRule("//a:t", {Bool("local", true)}),
                                     Suite({}, {"//a:t"}, {"local"})}),
                             Parsed({TestRule("//a:t", {Bool("local", false)}),
                                     Suite({}, {"//a:t"}, {"local"})})),
              IsEmpty());
  // The tag does count, and local turned on stays the test's finding.
  EXPECT_THAT(Filtered({"local"}, {"local"}, {}), SizeIs(1));
  EXPECT_THAT(Change({Bool("local", false)}, {Bool("local", true)}),
              ElementsAre("it gained the tags local"));
}

TEST(DiffTestGraphs, ASuiteThatGainsATagAndDropsAMemberIsTheTagsFinding) {
  std::vector<GraphFinding> findings =
      DiffTestGraphs(Parsed({TestRule("//a:t", {List("tags", {"slow"})}),
                             Suite({}, {"//a:t"})}),
                     Parsed({TestRule("//a:t", {List("tags", {"slow"})}),
                             Suite({}, {}, {"-slow"})}));
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].label, "//a:s");
  EXPECT_EQ(findings[0].kind, GraphFindingKind::kTag);
  // A member listed in `tests` is dropped by choice, tag or no tag.
  findings =
      DiffTestGraphs(Parsed({TestRule("//a:t"), Suite({"//a:t"}, {"//a:t"})}),
                     Parsed({TestRule("//a:t"), Suite({}, {}, {"-slow"})}));
  ASSERT_EQ(findings.size(), 2);
  EXPECT_EQ(findings[1].kind, GraphFindingKind::kMembers);
}

TEST(DiffTestGraphs, AMemberOfAnExplicitTestsListIsNeverExplainedAway) {
  // Listed by name, a test stays in the suite whatever its tags: dropping it
  // is a choice, with or without a gained tag.
  std::vector<GraphFinding> findings = DiffTestGraphs(
      Parsed({TestRule("//a:t"), Suite({"//a:t"}, {"//a:t"})}),
      Parsed({TestRule("//a:t", {List("tags", {"manual"})}), Suite({}, {})}));
  ASSERT_EQ(findings.size(), 2);
  EXPECT_EQ(findings[0].label, "//a:s");
  EXPECT_EQ(findings[1].label, "//a:t");
  EXPECT_THAT(DiffTestGraphs(Parsed({TestRule("//a:t"), Suite({"//a:t"}, {})}),
                             Parsed({TestRule("//a:t"), Suite({}, {})}))
                  .size(),
              Eq(1));
}

TEST(DiffTestGraphs, AMemberTheBaseGraphDoesNotHoldIsStillADroppedMember) {
  // A suite naming a label that is no rule of the base, a test of the tip.
  std::vector<GraphFinding> findings =
      DiffTestGraphs(Parsed({Suite({}, {"//a:ghost"})}),
                     Parsed({TestRule("//a:ghost"), Suite({}, {})}));
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].label, "//a:s");
}

TEST(DiffTestGraphs, AMemberAddedToASuiteIsSilent) {
  EXPECT_THAT(
      DiffTestGraphs(
          Parsed({TestRule("//a:t"),
                  Rule("//a:s", "test_suite", {List("tests", {})})}),
          Parsed({TestRule("//a:t"),
                  Rule("//a:s", "test_suite", {List("tests", {"//a:t"})})})),
      IsEmpty());
}

TEST(DiffTestGraphs, ADirectDepRemovedIsAFindingAndOneAddedIsSilent) {
  EXPECT_THAT(Change({List("deps", {"//a:cases", "//a:y"})},
                     {List("deps", {"//a:y", "//a:z"})}),
              ElementsAre("it dropped the deps //a:cases from its deps"));
}

TEST(DiffTestGraphs, AChangedRuleClassIsAFinding) {
  std::vector<GraphFinding> findings =
      DiffTestGraphs(Parsed({Rule("//a:t", "_tlc_test")}),
                     Parsed({Rule("//a:t", "_empty_test")}));
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].what,
            "its rule class changed from _tlc_test to _empty_test");
  EXPECT_EQ(findings[0].kind, GraphFindingKind::kRuleClass);
}

TEST(DiffTestGraphs, ASuiteGainingAnyTagIsAFinding) {
  // Its tags filter its members.
  std::vector<GraphFinding> findings = DiffTestGraphs(
      Parsed({TestRule("//a:t"), Suite({}, {"//a:t"})}),
      Parsed({TestRule("//a:t"), Suite({}, {"//a:t"}, {"-slow"})}));
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].label, "//a:s");
  EXPECT_EQ(findings[0].what, "it gained the tags -slow");
  // A test gaining a tag outside the weakening set is not.
  EXPECT_THAT(Change({}, {List("tags", {"slow"})}), IsEmpty());
}

TEST(FormatGraphDiffReport, SaysAcceptedWithNoFindings) {
  TestGraph graph = Parsed({TestRule("//a:t")});
  EXPECT_EQ(FormatGraphDiffReport(CompareTestGraphs(graph, graph)),
            "graph_diff: ACCEPTED\n"
            "tests: 1 at base, 1 at tip\n"
            "no findings\n");
}

TEST(FormatGraphDiffReport, PrintsOneLineForEachFindingAndTheWayOut) {
  EXPECT_EQ(
      FormatGraphDiffReport(
          CompareTestGraphs(Parsed({TestRule("//a:t"), TestRule("//a:u")}),
                            Parsed({TestRule("//a:u")}))),
      "graph_diff: REJECTED\n"
      "tests: 2 at base, 1 at tip\n"
      "//a:t: it is gone from the graph (a deleted test or suite; a rename "
      "is one gone and one added); fix: restore it, or say why in a "
      "`Weakens: REASON` trailer; see docs/rules/process/test-weakening.md\n");
}

// A graph of one rule of `rule_class` that prints each attribute of the
// query but `left_out`; a test rule prints them all.
std::string RuleWithAttributes(const std::string &rule_class,
                               std::string_view left_out) {
  std::vector<std::string> attributes;
  for (std::string_view name : graph_attribute::kAll) {
    if (name != left_out) attributes.push_back(Bool(std::string(name), false));
  }
  return Rule("//a:t", rule_class, attributes);
}

TEST(CheckGraphAttributes, AGraphThatPrintsEveryAttributeIsClean) {
  EXPECT_THAT(CheckGraphAttributes(Stream({RuleWithAttributes("cc_test", "")})),
              absl_testing::IsOk());
}

TEST(CheckGraphAttributes, AnAttributeNoRulePrintedIsRefused) {
  // `env` is optional for a test, so the other check does not see it go.
  EXPECT_THAT(
      CheckGraphAttributes(Stream({RuleWithAttributes("cc_test", "env")})),
      StatusIs(absl::StatusCode::kInvalidArgument,
               AllOf(HasSubstr("env"), HasSubstr("no rule prints it"),
                     HasSubstr("fix: "), HasSubstr("GRAPH_ATTRIBUTES"))));
}

TEST(CheckGraphAttributes, ATestRuleThatLacksWhatEveryTestPrintsIsRefused) {
  // Another rule prints `size`, so it is not the first check that refuses.
  EXPECT_THAT(
      CheckGraphAttributes(Stream({RuleWithAttributes("filegroup", ""),
                                   RuleWithAttributes("py_test", "size")})),
      StatusIs(absl::StatusCode::kInvalidArgument,
               AllOf(HasSubstr("//a:t"), HasSubstr("size"), HasSubstr("fix: "),
                     HasSubstr("GRAPH_ATTRIBUTES"))));
}

TEST(CheckGraphAttributes, ATestSuiteNeedsNoSizeAndASourceFileNoAttribute) {
  EXPECT_THAT(CheckGraphAttributes(Stream(
                  {RuleWithAttributes("cc_test", ""),
                   RuleWithAttributes("test_suite", "size"),
                   R"({"type":"SOURCE_FILE","sourceFile":{"name":"//a:f"}})"})),
              absl_testing::IsOk());
}

TEST(CheckGraphAttributes, ALineThatHoldsNoRuleIsLeftToTheParser) {
  // Not JSON, and a `rule` that is no object: ParseTestGraph judges those.
  EXPECT_THAT(CheckGraphAttributes(Stream({"not json", R"({"rule":3})",
                                           RuleWithAttributes("cc_test", "")})),
              absl_testing::IsOk());
}

}  // namespace
}  // namespace dcfs
