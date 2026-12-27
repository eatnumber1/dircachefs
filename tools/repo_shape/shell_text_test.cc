// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/shell_text.h"

#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

// A shebang in the text of this file would be counted as one of ours
// (docs/rules/style/cpp-over-shell.md).
std::string Shebang(std::string_view program) {
  return absl::StrCat("#", "!", program);
}

TEST(SimpleCommands, SplitsAtEachSeparator) {
  EXPECT_THAT(
      SimpleCommands("a b;c&d|e (f)  # g; h"),
      ElementsAre(ElementsAre("a", "b"), ElementsAre("c"), ElementsAre("d"),
                  ElementsAre("e"), ElementsAre("f")));
  EXPECT_THAT(SimpleCommands("# a"), IsEmpty());
}

TEST(SimpleCommands, KeepsAQuotedSeparatorInItsWord) {
  EXPECT_THAT(
      SimpleCommands(R"(a 'b;$(c)' "d|e" f\;g h#i)"),
      ElementsAre(ElementsAre("a", "'b;$(c)'", R"("d|e")", R"(f\;g)", "h#i")));
  EXPECT_THAT(SimpleCommands(R"(a 'b\' c)"),
              ElementsAre(ElementsAre("a", R"('b\')", "c")));
}

TEST(SimpleCommands, ReadsWhatASubstitutionRuns) {
  EXPECT_THAT(
      SimpleCommands(R"(a "b $(c "d;" `e`) f" `g` h)"),
      ElementsAre(ElementsAre("a", R"("b )"), ElementsAre("c", R"("d;")"),
                  ElementsAre("e"), ElementsAre(R"( f")"), ElementsAre("g"),
                  ElementsAre("h")));
}

TEST(IsShellShebang, IsTrueForEachShell) {
  for (std::string_view program :
       {"/bin/sh", "/bin/bash", "/bin/dash", "/bin/ash", "/bin/ksh", "/bin/zsh",
        "/bin/busybox sh", "/usr/bin/env bash"}) {
    EXPECT_TRUE(IsShellShebang(Shebang(program))) << program;
  }
}

TEST(IsShellShebang, IsFalseForAnotherInterpreter) {
  for (std::string_view program :
       {"/usr/bin/env python3", "/usr/bin/tclsh", "/usr/bin/wish"}) {
    EXPECT_FALSE(IsShellShebang(Shebang(program))) << program;
  }
  EXPECT_FALSE(IsShellShebang("echo sh"));
}

TEST(CountShebangLiterals, CountsEachSpelling) {
  for (std::string_view program : {"/bin/sh",
                                   "/bin/bash",
                                   "/usr/bin/env sh",
                                   "/usr/bin/env bash",
                                   " /bin/sh",
                                   "/bin/dash",
                                   "/usr/bin/env -S bash -e",
                                   "/bin/busybox sh",
                                   "/bin/env bash",
                                   "/usr/bin/env --split-string=S bash",
                                   "/usr/bin/env /bin/bash",
                                   "/usr/bin/env -i sh",
                                   "/usr/bin/env -u NAME bash",
                                   "/usr/bin/env FOO=1 sh",
                                   "/usr/bin/env -C dir sh",
                                   "/bin/busybox ash",
                                   "/bin//sh",
                                   "/usr/local/c++/bin/bash",
                                   "/usr/local/bin/bash",
                                   "/bin/zsh"}) {
    EXPECT_EQ(
        CountShebangLiterals(absl::StrCat("X = \"", Shebang(program), "\\n\"")),
        1)
        << program;
  }
}

TEST(CountShebangLiterals, CountsEachOfOneText) {
  EXPECT_EQ(CountShebangLiterals(absl::StrCat(Shebang("/bin/sh"), "\n",
                                              Shebang("/bin/bash"), " ",
                                              Shebang("/bin/sh"))),
            3);
}

TEST(CountShebangLiterals, PassesOverOtherPrograms) {
  for (std::string_view program :
       {"/usr/bin/env python3", "/usr/bin/tclsh", "/bin/shellcheck",
        "/bin/bashful", "/bin/sh-x"}) {
    EXPECT_EQ(CountShebangLiterals(Shebang(program)), 0) << program;
  }
}

TEST(CountShellCodeLines, LeavesOutBlankAndCommentLines) {
  EXPECT_EQ(CountShellCodeLines("# a\n\n  # b\necho hi # c\n\t\nexit\n"), 2);
}

TEST(CountSleeps, CountsASleepWithAnArgument) {
  EXPECT_EQ(CountSleeps("sleep 1\n\tsleep 0.1\nsleep \"$n\"\n"
                        "f() { sleep $n; }\nx && sleep 2\n"),
            5);
}

TEST(CountSleeps, PassesOverTheWordAndComments) {
  EXPECT_EQ(CountSleeps("echo hi # sleep 2\nsleeping 5\n# sleep 5\n"
                        "grep \"disk sleep)\" f\nrequire sleep sort\n"),
            0);
}

TEST(CountAbsentDefaults, CountsAValueThatIsMadeUp) {
  for (std::string_view line :
       {"n=$(cat f || echo 0)", "n=$(cat f) || echo '0'",
        "text=$(cat f || echo \"\")", "[ \"${n:-0}\" -gt 0 ]", ": \"${n:=0}\"",
        "BASE=$(testutil reclaim-counters) || BASE=\"0 0\"",
        "\tHANDLE=$(handle \"$F\") || HANDLE=\"\"",
        "awk '{ n = $2 } END { print n + 0 }' f",
        "\tEND { print a + 0, b+0 }' f", "\tprintf \"%d\", v + 0 }' f"}) {
    EXPECT_EQ(CountAbsentDefaults(line), 1) << line;
  }
}

TEST(CountAbsentDefaults, PassesOverALineThatMakesNoneUp) {
  for (std::string_view line :
       {"# n=$(cat f || echo 0)", "echo 0 >/proc/sys/vm/swappiness",
        "cat f || fail read 'no f'", "[ \"$a\" = b ] || ok=0",
        "n=$(count) || failed=1", "[ -n \"${n:-}\" ]", "size=${SIZE:-64}",
        "awk '{ print n + 1 }' f", "end=$((start + 01))",
        "mode=${mode:-0755}"}) {
    EXPECT_EQ(CountAbsentDefaults(line), 0) << line;
  }
}

TEST(SourcesLibSh, NeedsTheLineThatSourcesIt) {
  EXPECT_TRUE(SourcesLibSh("# a\n  . \"$(dirname \"$0\")/lib.sh\"\n"));
  EXPECT_FALSE(SourcesLibSh("# . \"$(dirname \"$0\")/lib.sh\"\n"));
  EXPECT_FALSE(SourcesLibSh(". \"$(dirname \"$0\")/helper.sh\"\n"));
}

TEST(DefinesFunction, SeesEachSpelling) {
  EXPECT_TRUE(DefinesFunction("a\nf() {\n:\n}\n"));
  EXPECT_TRUE(DefinesFunction("f()\n{\n:\n}\n"));
  EXPECT_TRUE(DefinesFunction("function f {\n:\n}\n"));
  EXPECT_TRUE(DefinesFunction("function f() {\n:\n}\n"));
  EXPECT_FALSE(DefinesFunction("echo 'f() {'\n"));
}

TEST(EndsByRunningOneBinary, IsTrueForOneCommand) {
  for (std::string_view last :
       {"exec /bin/x", "/bin/x a", R"(exec /bin/x "$@" >log 2>&1)",
        R"(exec "/bin/x" "a|b")",
        // A continued line.
        "exec /bin/x \\\n  --flag", "exec /bin/x \\\n  --flag \\\n  --other",
        "exec /bin/x \\\n# (see the README)", "exec /bin/x\n\\\n# note",
        "exec /bin/x a\\ ",
        // A separator that is quoted or escaped is text.
        R"(exec /bin/x "a;b")", R"(exec /bin/x "a&b")",
        R"js(exec /bin/x "f(x)")js", "exec /bin/x 'a;b'",
        "exec /bin/x '$(a b)'", R"(exec /bin/x a\;b)",
        R"(exec /bin/x "a\"b;c")"}) {
    EXPECT_TRUE(EndsByRunningOneBinary(absl::StrCat("a\n", last, "\n")))
        << last;
  }
}

TEST(EndsByRunningOneBinary, IsFalseForAnotherEnd) {
  for (std::string_view last :
       {"exit 0", "exec x", "exec /bin/x; echo done",
        "exec /bin/x >log;echo done", "/bin/x >log&",
        // An escaped backslash does not continue its line.
        "exec /bin/x arg\\\\\n--flag",
        // A substitution between double quotes runs.
        R"js(exec /bin/x "$(a b)")js", R"(exec /bin/x "`a b`")",
        // The quote has no end.
        "exec /bin/x \"a;b\\ ", R"(exec /bin/x "abc;rm)", ""}) {
    EXPECT_FALSE(EndsByRunningOneBinary(absl::StrCat(last, "\n"))) << last;
  }
}

TEST(EndsByRunningOneBinary, ReadsAContinuationThatTheTextEndsIn) {
  EXPECT_TRUE(EndsByRunningOneBinary("exec /bin/x \\\n"));
}

}  // namespace
}  // namespace dcfs
