// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/comment_text.h"

#include <string>
#include <string_view>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::IsEmpty;
using ::testing::Pair;

auto Alone(int number, std::string_view text) {
  return Pair(number, AllOf(Field(&CommentLine::text, text),
                            Field(&CommentLine::alone, true)));
}

auto Beside(int number, std::string_view text) {
  return Pair(number, AllOf(Field(&CommentLine::text, text),
                            Field(&CommentLine::alone, false)));
}

TEST(HasKnownComments, IsTrueOfCodeInTheLanguagesWeWrite) {
  for (std::string_view path : {"a/x.cc", "a/x.h", "a/x.c", "a/x.sh", "a/x.py",
                                "a/x.bzl", "a/BUILD", "a/BUILD.bazel"}) {
    EXPECT_TRUE(HasKnownComments(path)) << path;
  }
  for (std::string_view path :
       {"a/x.md", "a/x.tla", "a/x.proto", "a/x.sql", "a/x"}) {
    EXPECT_FALSE(HasKnownComments(path)) << path;
  }
}

TEST(ReadComments, ReadsBothFormsOfCxx) {
  EXPECT_THAT(
      ReadComments("x.cc", R"src(// one
int a;  // two
/* three
   four */ int b;
const char *k = "// no";
/* five */ /* six */
)src"),
      ElementsAre(Alone(1, "// one"), Beside(2, "// two"), Alone(3, "/* three"),
                  Beside(4, "   four */"), Alone(6, "/* five */ /* six */")));
}

TEST(ReadComments, ReadsShellOutsideItsQuotes) {
  EXPECT_THAT(ReadComments("x.sh", R"src(# one
echo hi  # two
echo "# no" '# no' $# ${#x} a#b \# "\"# no"
echo '\' # three
(# four
)src"),
              ElementsAre(Alone(1, "# one"), Beside(2, "# two"),
                          Beside(4, "# three"), Beside(5, "# four")));
}

TEST(ReadComments, ReadsPythonOutsideItsStrings) {
  EXPECT_THAT(
      ReadComments("x.py", R"src("""A docstring. # no"""
x = "# no"  # one
y = '\'# no'
z = '''
# no
'''
# two
w = "not closed # no
# three
)src"),
      ElementsAre(Beside(2, "# one"), Alone(7, "# two"), Alone(9, "# three")));
}

TEST(ReadComments, EndsWithATextThatClosesNothing) {
  EXPECT_THAT(ReadComments("x.py", R"("""never closed # no)"), IsEmpty());
  EXPECT_THAT(ReadComments("x.py", "x = 'never closed # no"), IsEmpty());
  EXPECT_THAT(ReadComments("x.py", "# no newline"),
              ElementsAre(Alone(1, "# no newline")));
  EXPECT_THAT(ReadComments("x.sh", "# no newline"),
              ElementsAre(Alone(1, "# no newline")));
}

TEST(ReadComments, FindsNoneInAnUnknownLanguage) {
  EXPECT_THAT(ReadComments("x.txt", "# one\n// two\n"), IsEmpty());
}

TEST(ReadProse, LeavesOutTheFencesOfMarkdown) {
  EXPECT_THAT(ReadProse("x.md", "one\n```text\ntwo\n```\nthree\n"),
              ElementsAre(Pair(1, "one"), Pair(5, "three")));
}

TEST(ReadProse, HasTheDocstringsOfPythonAndNoOtherString) {
  EXPECT_THAT(ReadProse("x.py", R"src("""one"""
x = "no"
f(
    "no",
    [
        "no"])
def g():
    '''two
    three'''
    # four
)src"),
              ElementsAre(Pair(1, R"("""one""")"), Pair(8, "'''two"),
                          Pair(9, "    three'''"), Pair(10, "# four")));
  EXPECT_THAT(ReadProse("x.bzl", R"("""no""")"), IsEmpty());
}

TEST(ReadProse, HasADocstringThatIsRawOrUnicode) {
  EXPECT_THAT(ReadProse("x.py", R"src(r"""one"""
class C:
    U'two'
x = r"no"
br"no"
)src"),
              ElementsAre(Pair(1, R"("""one""")"), Pair(3, "'two'")));
}

TEST(ReadProse, HasTheCommentsOfTla) {
  EXPECT_THAT(ReadProse("x.tla", R"src(---- MODULE x ----
\* one
(* two
   three *) y == "no"
)src"),
              ElementsAre(Pair(2, R"(\* one)"), Pair(3, "(* two"),
                          Pair(4, "   three *)")));
}

TEST(WithoutCommentsOf, KeepsTheCodeAndTheLines) {
  EXPECT_EQ(WithoutCommentsOf("x.cc", "/* a\n */ int b;  // c\n"),
            "    \n    int b;      \n");
  EXPECT_EQ(WithoutCommentsOf("x.proto", "int32 b = 1;  // c\n"),
            "int32 b = 1;      \n");
  EXPECT_EQ(WithoutCommentsOf("x.sh", "b  # c\n"), "b     \n");
  EXPECT_EQ(WithoutCommentsOf("x.tla", "(* a\n*) b\n"), "    \n   b\n");
  EXPECT_EQ(WithoutCommentsOf("x.txt", "# a\n"), "# a\n");
}

TEST(CodeOf, LeavesOutCommentsAndWhatStringsHold) {
  EXPECT_EQ(CodeOf("a.cc", "f(\"a\"); // b\n"), "f(   );     \n");
  EXPECT_EQ(CodeOf("a.sh", R"(f "a \" b" 'c\' \d # e)"),
            R"(f "      " '  '       )");
  EXPECT_EQ(CodeOf("a.sh", "f 'a\nb"), "f ' \n ");
  EXPECT_EQ(CodeOf("a.sh", "f \"a\\"), "f \"  ");
  EXPECT_EQ(CodeOf("a.sh", "f \\"), "f  ");
  EXPECT_EQ(CodeOf("a.py", "f('a', \"\"\"b\nc\"\"\")  # d\n"),
            "f(' ', \"\"\" \n \"\"\")     \n");
  EXPECT_EQ(CodeOf("a.py", "f('', 'a\nb)"), "f('', ' \nb)");
}

}  // namespace
}  // namespace dcfs
