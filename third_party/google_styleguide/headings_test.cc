// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rendered Google style guides hold headings each guide has had for years
// and that docs/style.md and the reviewers' prompts rely on: a bad render, or a
// guide upstream has restructured, fails here and not in a reviewer's hands.
#include <string>
#include <string_view>

#include "absl/container/flat_hash_set.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::testing::IsSupersetOf;

// The headings of the guide the variable `name` holds the path of.
absl::flat_hash_set<std::string> Headings(std::string_view name) {
  absl::StatusOr<std::string> guide = ScriptReadFile(ScriptPathFromEnv(name));
  EXPECT_THAT(guide, absl_testing::IsOk());
  absl::flat_hash_set<std::string> headings;
  for (std::string_view line : absl::StrSplit(*guide, '\n')) {
    std::string heading;
    if (RE2::FullMatch(line, "#{1,6} (.+)", &heading)) {
      headings.emplace(absl::StripAsciiWhitespace(heading));
    }
  }
  return headings;
}

TEST(RenderedGuidesTest, Cpp) {
  EXPECT_THAT(
      Headings("CPP_GUIDE"),
      IsSupersetOf({"Google C++ Style Guide", "Header Files", "Naming",
                    "Static and Global Variables", "Comments", "Exceptions"}));
}

TEST(RenderedGuidesTest, Python) {
  EXPECT_THAT(
      Headings("PYTHON_GUIDE"),
      IsSupersetOf({"Google Python Style Guide", "2 Python Language Rules",
                    "3 Python Style Rules", "3.8 Comments and Docstrings"}));
}

TEST(RenderedGuidesTest, Shell) {
  EXPECT_THAT(Headings("SHELL_GUIDE"),
              IsSupersetOf({"Shell Style Guide", "Which Shell to Use",
                            "Naming Conventions", "Function Comments"}));
}

TEST(RenderedGuidesTest, Markdown) {
  EXPECT_THAT(Headings("MARKDOWN_GUIDE"),
              IsSupersetOf({"Markdown style guide", "Document layout",
                            "Capitalization"}));
}

}  // namespace
}  // namespace dcfs
