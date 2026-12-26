// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/module_file.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Pair;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAre;

TEST(ParseModuleFileTest, ACallHasItsArgumentsStrings) {
  ASSERT_OK_AND_ASSIGN(std::vector<ModuleCall> calls, ParseModuleFile(R"re(
# comment("no", call = "here")
bazel_dep(name = "re2", version = '1.0', dev = True)
pip.parse(
    urls = [
        "https://a/b",  # a "quoted" comment
        "https://c"
        "/d",
    ],
    debs = {
        "x.deb": "00",
        "y.deb": ["11", "lib"],
    },
    positional,
)
)re"));
  ASSERT_THAT(calls, SizeIs(2));
  EXPECT_EQ(calls[0].function, "bazel_dep");
  EXPECT_THAT(calls[0].arguments,
              UnorderedElementsAre(Pair("name", ElementsAre("re2")),
                                   Pair("version", ElementsAre("1.0")),
                                   Pair("dev", IsEmpty())));
  EXPECT_EQ(calls[1].function, "pip.parse");
  EXPECT_THAT(calls[1].arguments,
              UnorderedElementsAre(
                  Pair("urls", ElementsAre("https://a/b", "https://c/d")),
                  Pair("debs", ElementsAre("x.deb", "y.deb"))));
}

TEST(ParseModuleFileTest, AnAssignedCallIsNoStatement) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<ModuleCall> calls,
      ParseModuleFile("x = use_extension(\"a\", \"b\")\nx.y(name = \"n\")\n"
                      "V = \"1\"\nf()\n"));
  ASSERT_THAT(calls, SizeIs(2));
  EXPECT_EQ(calls[0].function, "x.y");
  EXPECT_EQ(calls[1].function, "f");
}

TEST(ParseModuleFileTest, AComputedValueHasNoStrings) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<ModuleCall> calls,
      ParseModuleFile(R"re(f(a = "x" + V, b = "%s" % V, c = V, d = ["a"] + W,
                             e = g(h = "i"), k = [], l = ("m"),
                             n = ["a" + "b"], o = ["a", X],
                             p = {"a": ["b", f("c")]}))re"));
  ASSERT_THAT(calls, SizeIs(1));
  EXPECT_THAT(calls[0].arguments,
              UnorderedElementsAre(Pair("a", IsEmpty()), Pair("b", IsEmpty()),
                                   Pair("c", IsEmpty()), Pair("d", IsEmpty()),
                                   Pair("e", IsEmpty()), Pair("k", IsEmpty()),
                                   Pair("l", IsEmpty()), Pair("n", IsEmpty()),
                                   Pair("o", IsEmpty()), Pair("p", IsEmpty())));
}

TEST(ParseModuleFileTest, AnIndexOrAComparisonComputesAValue) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<ModuleCall> calls,
      ParseModuleFile("f(a = [\"x\"][0], b = [\"x\"][\"y\"], c = \"x\"[0],"
                      " d = [\"x\"] \"y\", e = V == \"x\", (V) == \"x\")"));
  ASSERT_THAT(calls, SizeIs(1));
  EXPECT_THAT(calls[0].arguments,
              UnorderedElementsAre(Pair("a", IsEmpty()), Pair("b", IsEmpty()),
                                   Pair("c", IsEmpty()), Pair("d", IsEmpty()),
                                   Pair("e", IsEmpty())));
}

TEST(ParseModuleFileTest, AParenthesisBehindNoNameIsNoCall) {
  ASSERT_OK_AND_ASSIGN(std::vector<ModuleCall> calls,
                       ParseModuleFile("(\"a\")\nf()\n"));
  ASSERT_THAT(calls, SizeIs(1));
  EXPECT_EQ(calls[0].function, "f");
}

TEST(ParseModuleFileTest, AConstantInAListComputesNothing) {
  ASSERT_OK_AND_ASSIGN(std::vector<ModuleCall> calls,
                       ParseModuleFile("f(a = ['x', None, 1, True, ['y']])"));
  ASSERT_THAT(calls, SizeIs(1));
  EXPECT_THAT(calls[0].arguments,
              UnorderedElementsAre(Pair("a", ElementsAre("x"))));
}

TEST(ParseModuleFileTest, StringsInEveryQuoteAreRead) {
  ASSERT_OK_AND_ASSIGN(std::vector<ModuleCall> calls, ParseModuleFile(R"re(f(
    a = """cc(name = "x")
) \n""",
    b = '''it's''',
    c = "say \"hi\"\t",
    d = r"\d+",
    e = "",
))re"));
  ASSERT_THAT(calls, SizeIs(1));
  EXPECT_EQ(calls[0].Text("a"), "cc(name = \"x\")\n) \\n");
  EXPECT_EQ(calls[0].Text("b"), "it's");
  EXPECT_EQ(calls[0].Text("c"), "say \"hi\"\t");
  EXPECT_EQ(calls[0].Text("d"), "\\d+");
  EXPECT_THAT(calls[0].arguments["e"], ElementsAre(""));
}

TEST(ModuleCallTest, TextIsOneStringOnly) {
  ASSERT_OK_AND_ASSIGN(std::vector<ModuleCall> calls,
                       ParseModuleFile("f(a = \"x\", b = [\"y\", \"z\"])"));
  ASSERT_THAT(calls, SizeIs(1));
  EXPECT_EQ(calls[0].Text("a"), "x");
  EXPECT_EQ(calls[0].Text("b"), "");
  EXPECT_EQ(calls[0].Text("c"), "");
}

TEST(ParseModuleFileTest, WhatDoesNotEndIsRefused) {
  EXPECT_THAT(ParseModuleFile("f(a = \"x\""),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("the call of f does not end")));
  EXPECT_THAT(ParseModuleFile("f(a = \"x\n)"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("a string that does not end: \"x")));
  EXPECT_THAT(ParseModuleFile("'x\nf()"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("a string that does not end: 'x")));
  EXPECT_THAT(ParseModuleFile("f(a = \"\\q\")"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("a string that cannot be read: \\q")));
}

}  // namespace
}  // namespace dcfs
