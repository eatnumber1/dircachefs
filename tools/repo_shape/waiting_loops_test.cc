// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/waiting_loops.h"

#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/repo_shape/comment_text.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::IsEmpty;

std::vector<WaitingLoop> Python(std::string_view text) {
  return PythonWaitingLoops(CodeOf("a.py", text));
}

std::vector<WaitingLoop> Shell(std::string_view text) {
  return ShellWaitingLoops(CodeOf("a.sh", text),
                           WithoutCommentsOf("a.sh", text));
}

std::vector<WaitingLoop> Cxx(std::string_view text) {
  return CxxWaitingLoops(CodeOf("a.cc", text));
}

auto Loop(int first, int last, bool sleeps, bool counts) {
  return AllOf(Field(&WaitingLoop::first_line, first),
               Field(&WaitingLoop::last_line, last),
               Field(&WaitingLoop::sleeps, sleeps),
               Field(&WaitingLoop::counts_attempts, counts));
}

auto Sleeps(int first, int last) { return Loop(first, last, true, false); }
auto Counts(int first, int last) { return Loop(first, last, false, true); }

TEST(IsNamedForAttempts, ReadsTheWordsOfAName) {
  for (std::string_view name :
       {"attempt", "attempts", "retry", "retries", "tries", "max_retries",
        "kMaxAttempts", "maxTries", "kTries", "MAX_TRIES", "Retry",
        "tries_left", "MAXRetries", "kHTTPRetries", "TRIES2"}) {
    EXPECT_TRUE(IsNamedForAttempts(name)) << name;
  }
  for (std::string_view name : {"entries", "countries", "ENTRIES", "tried"}) {
    EXPECT_FALSE(IsNamedForAttempts(name)) << name;
  }
}

TEST(PythonWaitingLoops, FindsALoopThatSleeps) {
  for (std::string_view call : {"time.sleep(1)", "sleep(1)", "asyncio.sleep(1)",
                                "self.clock.sleep(0.1)"}) {
    EXPECT_THAT(Python(absl::StrCat("x = 1\nfor x in xs:\n    ", call, "\n")),
                ElementsAre(Sleeps(2, 3)))
        << call;
  }
  EXPECT_THAT(Python("while x: time.sleep(1)\ny = 1\n"),
              ElementsAre(Sleeps(1, 1)));
  EXPECT_THAT(Python("while f(a,\n        b):\n  if y:\n    sleep(\n1)\n"),
              ElementsAre(Sleeps(1, 5)));
  EXPECT_THAT(Python("while a or \\\n    b:\n  sleep(1)\n"),
              ElementsAre(Sleeps(1, 3)));
}

TEST(PythonWaitingLoops, FindsALoopThatCountsAttempts) {
  for (std::string_view header :
       {"while attempts < 3:", "while self.retries <= MAX:",
        "while tries != 0:", "while attempt in left:",
        "for attempt in range(3):", "for _ in range(max_retries):",
        "while xs[1:] and attempts < 3:", "for number in range(xs[1:], tries):",
        "for number in range(f(), kMaxAttempts):",
        "for attempt in itertools.count():", "for attempt in count():"}) {
    EXPECT_THAT(Python(absl::StrCat(header, "\n    pass\n")),
                ElementsAre(Counts(1, 2)))
        << header;
  }
  EXPECT_THAT(Python("while attempts < 3:\n    sleep(1)\n"),
              ElementsAre(Loop(1, 2, true, true)));
}

TEST(PythonWaitingLoops, GivesASleepToTheInnermostLoop) {
  EXPECT_THAT(
      Python("for x in xs:\n    while f():\n        sleep(1)\n    g()\n"),
      ElementsAre(Sleeps(2, 3)));
  EXPECT_THAT(
      Python("for x in xs:\n    while f():\n        g()\n    sleep(1)\n"),
      ElementsAre(Sleeps(1, 4)));
  EXPECT_THAT(Python("while x:\n  y()\nelse:\n  sleep(1)\n"),
              ElementsAre(Sleeps(1, 4)));
  EXPECT_THAT(Python("while x:\n  sleep(1)\nwhile y:\n  sleep(1)\n"),
              ElementsAre(Sleeps(1, 2), Sleeps(3, 4)));
}

TEST(PythonWaitingLoops, ReadsOnBehindAStringOfManyLines) {
  EXPECT_THAT(Python("def f():\n    while x:\n        cmd = \"\"\"\n  a\n"
                     "\"\"\" % x\n        sleep(1)\n"),
              ElementsAre(Sleeps(2, 6)));
  EXPECT_THAT(Python("while x:\n    cmd = '''\n\n'''.format(x)\n"
                     "    sleep(1)\n\"\"\"A. '''\n\"\"\"\nsleep(1)\n"),
              ElementsAre(Sleeps(1, 5)));
}

TEST(PythonWaitingLoops, ReadsAHeaderThatDoesNotEnd) {
  EXPECT_THAT(Python("while tries < 3\n"), ElementsAre(Counts(1, 1)));
}

TEST(PythonWaitingLoops, FindsNoOtherLoop) {
  EXPECT_THAT(Python("import time\n"
                     "for entry in entries:\n    print(entry)\n"
                     "for n, row in enumerate(rows):\n    print(n, row)\n"
                     "while len(out) % 4:\n    out.append(0)\n"
                     "time.sleep(1)\n"
                     "for x in xs:\n"
                     "    def later():\n        time.sleep(1)\n"
                     "    print('sleep(1)')  # sleep(2)\n"
                     "if x:\n  pass\nelse:\n  sleep(1)\n"
                     "def f():\n  pass\nelse:\n  sleep(1)\n"
                     "if x:\n  while y:\n    f()\nelse:\n  sleep(1)\n"
                     "for n in range(3):\n    print(n)\n"
                     "while n < 3:\n    n += 1\n"
                     "while attempts_left():\n    pass\n"
                     "for retry_policy in policies:\n    print(x)\n"),
              IsEmpty());
}

TEST(ShellWaitingLoops, FindsALoopThatSleeps) {
  EXPECT_THAT(Shell("while :; do\n  sleep 1\ndone\n"),
              ElementsAre(Sleeps(1, 3)));
  EXPECT_THAT(Shell("until [ -e /x ]; do sleep 0.1; done\n"),
              ElementsAre(Sleeps(1, 1)));
  EXPECT_THAT(Shell("for f in a b; do\n  sleep \"$d\"\ndone\n"),
              ElementsAre(Sleeps(1, 3)));
  EXPECT_THAT(Shell("while true\ndo\n  echo hi && sleep 1\ndone\n"),
              ElementsAre(Sleeps(1, 4)));
  EXPECT_THAT(Shell("if x; then\n  while y; do\n    if ! sleep 1; then z; fi\n"
                    "  done\nfi\n"),
              ElementsAre(Sleeps(2, 4)));
  EXPECT_THAT(Shell("echo\nfor f in a; do\n  while :; do\n    sleep 1\n  done\n"
                    "done\n"),
              ElementsAre(Sleeps(3, 5)));
}

TEST(ShellWaitingLoops, FindsALoopThatCountsAttempts) {
  for (std::string_view header :
       {R"(while [ "$attempts" -lt 3 ])", "until (( retries >= 5 ))",
        "for attempt in 1 2 3", R"(while [ "$tries" != 0 ])"}) {
    EXPECT_THAT(Shell(absl::StrCat(header, "; do\n  :\ndone\n")),
                ElementsAre(Counts(1, 3)))
        << header;
  }
  EXPECT_THAT(Shell("while [ 1 -lt\\\n $tries ]\ndo\n:\ndone\n"),
              ElementsAre(Counts(1, 5)));
}

TEST(ShellWaitingLoops, FindsNoOtherLoop) {
  EXPECT_THAT(
      Shell("sleep 1\n"
            "for f in a b; do\n  echo $f\ndone\n"
            "for f in $tries; do\n  echo $f\ndone\n"
            "for ((;;)); do\n  echo $f\ndone\n"
            "while read -r line; do\n  echo \"$line\"\ndone < /etc/passwd\n"
            "echo \"sleep 5\"\n# while true; do sleep 1; done\n"
            "while [ -n \"$entries\" ]; do\n  shift\ndone\n"
            "while $retries; do\n  shift\ndone\n"
            "while [ $entries -lt 1 ]; do\n  shift\ndone\n"
            "for f in a b; do\n  echo sleep; do-x; sleep-x\ndone\n"
            "run() {\n  sleep 1\n}\ndone\ndo\n"),
      IsEmpty());
}

TEST(CxxWaitingLoops, FindsALoopThatSleeps) {
  for (std::string_view loop :
       {"while (true) { usleep(10); }", "for (;;) { nanosleep(&t, nullptr); }",
        "do { absl::SleepFor(d); } while (!done);",
        "for (auto& e : es) sleep(1);",
        "while (!ok()) std::this_thread::sleep_for(d);",
        "while (!ok()) if (x) { sleep(1); }",
        "while (!ok()) if (x) { f(); } else { sleep(1); }",
        "while (!ok()) BenchSleepMicros(kPoll);",
        "while (!ok()) sleep_micros(kPoll);",
        "while (!ok()) short_sleep(kPoll);"}) {
    EXPECT_THAT(Cxx(absl::StrCat("void f() {\n", loop, "\n}\n")),
                ElementsAre(Sleeps(2, 2)))
        << loop;
  }
  EXPECT_THAT(Cxx("for (int i : is) {\n  while (!ok()) {\n    usleep(1);\n"
                  "  }\n}\n"),
              ElementsAre(Sleeps(2, 4)));
}

TEST(CxxWaitingLoops, FindsALoopThatCountsAttempts) {
  for (std::string_view loop :
       {"for (int attempt = 0; attempt < 4; ++attempt) {}",
        "while (retries-- > 0) {}", "do {} while (++tries < kMax);",
        "for (int a = 0; a != kMaxAttempts; ++a) {}",
        "for (int i = 0; i < kAttempts; ++i) Use(i);",
        "while (maxTries-- > 0) {}"}) {
    EXPECT_THAT(Cxx(loop), ElementsAre(Counts(1, 1))) << loop;
  }
}

TEST(CxxWaitingLoops, FindsNoOtherLoop) {
  EXPECT_THAT(Cxx("void f() {\n"
                  "  for (const auto& e : entries) Use(e);\n"
                  "  for (int i = 0; i < n; ++i) {\n    Use(i);\n  }\n"
                  "  while (more()) Next();\n"
                  "  do {\n    Next();\n  } while (more());\n"
                  "  usleep(10);\n"
                  "  Log(\"sleep(1) in a while loop\");\n"
                  "  // while (true) { sleep(1); }\n"
                  "  /* for (int attempt = 0; attempt < 3; ++attempt) {} */\n"
                  "  const int kAttempts = 3;\n"
                  "  for (auto& retry : retries) Use(retry);\n"
                  "  while (AllAsleep(tasks)) Sleeper();\n"
                  "  while (x) asleep(task);\n"
                  "  auto g = [&] { sleep(1); };\n"
                  "}\n"),
              IsEmpty());
}

TEST(CxxWaitingLoops, ReadsCodeThatEndsTooEarly) {
  EXPECT_THAT(Cxx("for while do"), IsEmpty());
  EXPECT_THAT(Cxx("while (x"), IsEmpty());
  EXPECT_THAT(Cxx("do { x"), IsEmpty());
  EXPECT_THAT(Cxx("while (x) { sleep(1);"), ElementsAre(Sleeps(1, 1)));
  EXPECT_THAT(Cxx("while (x) sleep(1)"), ElementsAre(Sleeps(1, 1)));
  EXPECT_THAT(Cxx("{ while (x) sleep(1) }"), ElementsAre(Sleeps(1, 1)));
}

}  // namespace
}  // namespace dcfs
