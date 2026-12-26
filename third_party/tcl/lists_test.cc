// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// sources.bzl ($SOURCES_BZL) lists the sources of every object the pinned
// Makefile.in ($MAKEFILE_IN) links, and no other.
#include <cstddef>
#include <string>
#include <string_view>

#include "absl/container/btree_set.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::testing::Gt;
using ::testing::SizeIs;

TEST(TclSourcesTest, AreTheMakefilesObjects) {
  ASSERT_OK_AND_ASSIGN(std::string makefile,
                       ScriptReadFile(ScriptPathFromEnv("MAKEFILE_IN")));
  absl::StrReplaceAll({{"\\\n", " "}}, &makefile);
  // tclLoadNone is configure's --disable-load.
  absl::btree_set<std::string> wanted = {"tclLoadNone"};
  for (std::string_view list : {"GENERIC_OBJS", "UNIX_OBJS", "NOTIFY_OBJS",
                                "OO_OBJS", "TOMMATH_OBJS"}) {
    std::string objects;
    ASSERT_TRUE(RE2::PartialMatch(
        makefile, absl::StrCat("(?m)^", list, R"([ \t]*=[ \t]*(.*)$)"),
        &objects))
        << list;
    for (std::string_view object :
         absl::StrSplit(objects, absl::ByAnyChar(" \t"), absl::SkipEmpty())) {
      if (absl::ConsumeSuffix(&object, ".o")) wanted.emplace(object);
    }
  }
  // Fewer is a Makefile.in that was not understood.
  constexpr size_t kFewestObjects = 150;
  ASSERT_THAT(wanted, SizeIs(Gt(kFewestObjects)));

  ASSERT_OK_AND_ASSIGN(std::string sources,
                       ScriptReadFile(ScriptPathFromEnv("SOURCES_BZL")));
  std::string body;
  ASSERT_TRUE(
      RE2::PartialMatch(sources, R"((?ms)^TCL_SRCS = \[\n(.*?)^\])", &body));
  absl::btree_set<std::string> listed;
  std::string_view rest = body;
  std::string name;
  while (
      RE2::FindAndConsume(&rest, R"re("(?:[^"\n]*/)?([^"/\n]*)")re", &name)) {
    // Any other kind of file stays whole, and so is one that is not wanted.
    listed.emplace(absl::StripSuffix(name, ".c"));
  }
  EXPECT_EQ(listed, wanted);
}

}  // namespace
}  // namespace dcfs
