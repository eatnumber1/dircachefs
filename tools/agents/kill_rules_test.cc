// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rule on kills (kill_rules.h), as the guard applies it.
#include <sys/types.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/agents/bash_guard.h"
#include "tools/agents/guard_cases_testonly.h"
#include "tools/agents/process_table.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

constexpr std::string_view kRule = "docs/rules/process/kill-only-your-own.md";
// A lane with no agent.
constexpr std::string_view kQuietLane = "/home/test/dircachefs/lanes/lane-11";

// Judges commands as the guard of the lane kLane, or of `project_`, that the
// process `self_` runs.
class KillRulesTest : public testing::Test {
 protected:
  GuardVerdict Judge(std::string_view command) {
    ProcessTable table = processes_.Table(self_, user_);
    return JudgeHookInput(
        HookInput({.command = command}),
        {.project = project_,
         .home = kHome,
         .processes = table,
         .is_dirty = [](const std::string &) { return false; }});
  }

  // Expects a refusal by the rule on kills that says `says`.
  void ExpectRefused(std::string_view command, std::string_view says = "") {
    GuardVerdict verdict = Judge(command);
    ASSERT_THAT(RulesOf(verdict), ElementsAre(kRule)) << command;
    EXPECT_THAT(verdict.refusals[0].text(), HasSubstr(says));
  }

  // Expects a refusal because the guard cannot tell what is signalled.
  void ExpectUnread(std::string_view command) {
    ExpectRefused(command, "cannot be checked");
  }

  void ExpectAllowed(std::string_view command) {
    EXPECT_THAT(RulesOf(Judge(command)), IsEmpty()) << command;
  }

  FakeProcesses processes_;
  std::string_view project_ = kLane;
  pid_t self_ = kHook;
  uid_t user_ = syscalls::getuid();
};

// NOLINTBEGIN(cppcoreguidelines-avoid-magic-numbers): the numbers of made
// processes, each beside the commands that name it.
TEST_F(KillRulesTest, TheRefusalNamesTheProcessAndItsOwner) {
  ExpectRefused("kill 4242", "4242 (sleep, owner lane-9)");
  ExpectRefused("kill 4242", "; fix: leave it to its owner");
}

TEST_F(KillRulesTest, EverySignalAndEveryPidIsRead) {
  processes_.Add({.pid = 300, .name = "sleep", .directory = kLane});
  for (std::string_view command :
       {"kill -9 4242", "kill -KILL 4242", "kill -SIGTERM 4242",
        "kill -s TERM 4242", "kill -n 9 4242", "kill --signal TERM 4242",
        "kill -TERM 1 4242", "sudo kill 4242", "true && kill 4242",
        "echo x | kill 4242", "kill 300 4242", "kill 4242 300",
        // The last signal is the one that is sent.
        "kill -0 -s KILL 4242", "kill -0 -n 9 4242",
        "kill -0 --signal KILL 4242", "kill 4242 2>/dev/null", "kill 2"}) {
    processes_.Add({.pid = 2, .name = "kthreadd", .directory = "/"});
    ExpectRefused(command);
  }
  for (std::string_view command :
       {"kill 300", "kill 300 2>/dev/null", "kill -9 300 2>&1",
        "kill 300 1>/dev/null 2>&1", "kill 999999"}) {
    ExpectAllowed(command);
  }
}

TEST_F(KillRulesTest, AKillThatSignalsNothingIsAllowed) {
  for (std::string_view command :
       {"kill -l", "kill -L", "kill -l 9", "kill %1", "kill --list",
        "kill -0 4242", "kill -s 0 4242", "kill -n 0 4242", "kill -0 -- 4242",
        "kill -0 $PID", "kill -s", "echo kill 4242",
        "git commit -m 'kill 4242'", "grep kill 4242", "pgrep sleep",
        "pgrep -af '^sleep 600'"}) {
    ExpectAllowed(command);
  }
}

TEST_F(KillRulesTest, ATargetThatCannotBeReadIsRefused) {
  processes_.Add({.pid = 300, .name = "sleep", .directory = kLane});
  for (std::string_view command :
       {"kill $PID", "kill $(pgrep sleep)", "kill `pgrep x`", "kill ${P}",
        // Process groups.
        "kill -- -4242", "kill 0", "kill -- -1", "kill -9 -1",
        "kill -KILL -4242", "kill -s TERM -4242", "kill -n 9 -1",
        "kill --signal TERM -1", "kill -TERM -1 -2",
        // Bash reads no option after the first process.
        "kill 300 -1", "kill 300 -4242", "kill 4242 -l", "kill 4242 -0",
        "kill 4242 --list", "kill 300 -- 5", "kill %1 -1"}) {
    ExpectUnread(command);
  }
}

TEST_F(KillRulesTest, AKillThatAnotherCommandRunsIsChecked) {
  for (std::string_view command : {"bash -c 'kill 4242'",
                                   "sh -c \"echo hi && kill -9 4242\"",
                                   "eval kill 4242",
                                   "timeout 5 kill 4242",
                                   "timeout -s KILL 5 kill 4242",
                                   "nice kill 4242",
                                   "nice -n 5 kill 4242",
                                   "setsid kill 4242",
                                   "builtin kill 4242",
                                   "busybox kill 4242",
                                   "stdbuf -o0 kill 4242",
                                   "ionice -c3 kill 4242",
                                   "env FOO=1 timeout 5 kill 4242",
                                   "sudo -u root timeout 5 kill 4242",
                                   "timeout 5 sh -c 'kill 4242'",
                                   "nice -n 5 sh -c \"kill 4242\"",
                                   "setsid bash -c 'kill 4242'",
                                   "busybox sh -c 'kill 4242'",
                                   "env sh -c 'kill 4242'",
                                   "flock /tmp/x -c 'kill 4242'"}) {
    ExpectRefused(command, "lane-9");
  }
}

TEST_F(KillRulesTest, AKillInACompoundCommandIsChecked) {
  for (std::string_view command :
       {"for p in 1; do kill 4242; done", "while true; do kill 4242; done",
        "until false; do kill 4242; done", "if true; then kill 4242; fi",
        "if true; then :; else kill 4242; fi",
        "if false; then :; elif kill 4242; then :; fi", "{ kill 4242; }",
        "f() { kill 4242; }; f", "true || { kill 4242; }",
        "if kill 4242; then :; fi", "! kill 4242",
        "while kill 4242; do :; done", "function f { kill 4242; }; f",
        "function f() { kill 4242; }; f"}) {
    ExpectRefused(command, "lane-9");
  }
}

TEST_F(KillRulesTest, AKillWhoseTargetsComeFromItsInputIsRefused) {
  for (std::string_view command :
       {"pgrep -f '^x' | xargs kill", "xargs kill -9",
        "pgrep sleep | xargs -r kill", "ls | parallel kill",
        "pgrep x | xargs pkill", "echo 1 | xargs -n1 killall",
        "pgrep x | timeout 5 xargs kill", "pgrep x | sudo -u root xargs kill",
        "ls | nice -n 5 xargs -r kill", "echo 1 | timeout 5 parallel kill",
        "echo 1 | xargs sh -c 'kill $@' _",
        "echo 1 | xargs -n1 sh -c 'kill $0'"}) {
    ExpectUnread(command);
  }
  for (std::string_view command :
       {"ls | xargs wc -l", "pgrep sleep | xargs echo", "ls | xargs -n1 echo",
        "timeout 5 grep kill x", "sudo apt install killall",
        "nice -n 5 echo kill 4242", "timeout 5 ls",
        "timeout 5 sh -c 'echo kill'"}) {
    ExpectAllowed(command);
  }
}

TEST_F(KillRulesTest, PkillMatchesAsItDoes) {
  processes_.Add({.pid = 360, .name = "sleeper", .directory = kLane});
  // One that matched its own command line would break another rule.
  for (std::string_view command :
       {"pkill sleep", "pkill -x sleep", "pkill -9 slee", "pkill -i SLEEP",
        "pkill -f '^sleep 600'", "pkill -9 -f '^sleep 60'",
        "pkill -KILL -f '^sleep 60'", "pkill --signal TERM sleep",
        "pkill --exact sleep", "pkill --ignore-case SLEEP", "pkill -- sleep",
        "pkill '[]s]leep'"}) {
    ExpectRefused(command, "4242");
  }
  for (std::string_view command :
       {"pkill -x sleeper", "pkill nothing-by-this-name", "pkill SLEEP",
        "pkill -f '^sleep 601'", "pkill 'a\\.b'", "pkill 'a\\(b\\)'",
        "pkill 'a\\.b[xy]'", "pkill 'a\\[b\\]'"}) {
    ExpectAllowed(command);
  }
}

TEST_F(KillRulesTest, APkillThatSelectsByMoreIsRefused) {
  for (std::string_view command :
       {"pkill -u russ sleep", "pkill -P 1 sleep", "pkill -t pts/3",
        "pkill -s 4242", "pkill -g 4242", "pkill -F pidfile",
        "pkill --parent 1 sleep", "killall -u russ sleep"}) {
    ExpectRefused(command, "selects processes by more than a name");
  }
  ExpectUnread("pkill");
  ExpectUnread("pkill --signal");
  ExpectUnread("killall --exact");
  ExpectUnread("pkill '('");
}

TEST_F(KillRulesTest, APkillIsJudgedByEachProcessItMatches) {
  processes_.Add({.pid = 370, .name = "mytool", .directory = kLane});
  // One that ends as the guard looks.
  processes_.Add({.pid = 381, .name = "mytool", .directory = kOtherLane});
  RemoveAll(absl::StrCat(processes_.root(), "/381/comm"));
  ExpectAllowed("pkill mytool");
  processes_.Add({.pid = 371, .name = "mytool", .directory = kOtherLane});
  ExpectRefused("pkill mytool", "signals 371 (mytool, owner lane-9), which");
  processes_.Add({.pid = 380, .name = "mytool", .directory = ""});
  ExpectUnread("pkill mytool");
}

TEST_F(KillRulesTest, KillallMatchesAsItDoes) {
  processes_.Add({.pid = 390, .name = "mytool", .directory = kLane});
  // As the kernel cuts a name.
  processes_.Add(
      {.pid = 391, .name = "abcdefghijklmno", .directory = kOtherLane});
  processes_.Add({.pid = 392, .name = "x[y", .directory = kOtherLane});
  processes_.Add({.pid = 393, .name = "c++", .directory = kOtherLane});
  for (std::string_view command :
       {"killall sleep", "killall -9 sleep", "killall -s TERM sleep",
        "killall mytool sleep", "killall sleep mytool", "killall -I SLEEP",
        "killall -r slee", "killall --regexp slee",
        "killall abcdefghijklmnopqrs", "killall 'x[y'", "killall 'c++'"}) {
    ExpectRefused(command, "lane-9");
  }
  for (std::string_view command :
       {"killall mytool", "killall nothing-by-this-name", "killall slee",
        // It asks before each signal.
        "killall -i SLEEP", "killall SLEEP", "killall -r '^nothing$'",
        "killall abcdefghijklmnX", "killall 'a[b'", "killall '*x'",
        "killall 'a\\d'", "killall 'g++'"}) {
    ExpectAllowed(command);
  }
  ExpectUnread("killall /usr/bin/sleep");
  ExpectUnread("killall -r 'a[b'");
}

TEST_F(KillRulesTest, APatternThatTheGuardReadsOtherwiseIsRefused) {
  for (std::string_view command :
       {R"(pkill '\<sleep\>')", "pkill 'sl[[:alpha:]]ep'",
        "killall -r '[[:alpha:]]leep'", "pkill 'sl[[=e=]]ep'",
        "pkill 'slee[p[:digit:]]'", "killall -r 'slee[p[=p=]]'",
        "pkill 'a[b[.c.]]'", R"(pkill 'sl\d')", R"(pkill 'slee\Zp')",
        R"(pkill "a\'b")", R"(pkill 'a\`b')", R"(killall -r 'a\Ab')",
        R"(pkill '[\.]x')", R"(pkill 'a[\]]')", R"(killall -r 'a[^\]b]')",
        R"(pkill '\\[\]]')"}) {
    ExpectRefused(command, "extended-regular-expression");
  }
  constexpr size_t kLong = 100000;
  ExpectRefused(absl::StrCat("pkill '", std::string(kLong, '['), "\\x]'"),
                "extended-regular-expression");
}

TEST_F(KillRulesTest, WhatRunsInTheCallersLaneIsItsOwn) {
  std::string gate = absl::StrCat(kLane, ".gate");
  std::string longer = absl::StrCat(kLane, "0/dcfs");
  std::string deleted = absl::StrCat(kOtherLane, "/x (deleted)");
  processes_.Add({.pid = 300, .name = "sleep", .directory = kLane});
  processes_.Add({.pid = 301, .name = "sleep", .directory = gate});
  processes_.Add({.pid = 302, .name = "sleep", .directory = longer});
  processes_.Add({.pid = 303, .name = "sleep", .directory = deleted});
  ExpectAllowed("kill 300");
  ExpectAllowed("kill -9 301");
  ExpectRefused("kill 302", "lane-80");
  ExpectRefused("kill 303", "lane-9");
}

TEST_F(KillRulesTest, TheMainCheckoutDoesNotOwnItsLanes) {
  std::string docs = absl::StrCat(kMain, "/docs");
  processes_.Add({.pid = 340, .name = "sleep", .directory = docs});
  ExpectRefused("kill 340", "the main checkout");
  project_ = kMain;
  ExpectAllowed("kill 340");
  ExpectRefused("kill 4242", "lane-9");
}

TEST_F(KillRulesTest, OutsideACheckoutNoDirectoryIsItsOwn) {
  processes_.Add(
      {.pid = 341, .name = "sleep", .directory = "/tmp", .parent = 1});
  project_ = "";
  ExpectRefused("kill 341", "no lane");
}

TEST_F(KillRulesTest, WhatTheCallerStartedIsItsOwn) {
  // In its session, below it, and neither.
  processes_.Add({.pid = 310,
                  .name = "sleep",
                  .directory = "/tmp",
                  .parent = 1,
                  .session = kCaller});
  processes_.Add(
      {.pid = 320, .name = "setsid", .directory = "/tmp", .parent = kCaller});
  processes_.Add({.pid = 321,
                  .name = "sleep",
                  .directory = "/tmp",
                  .parent = 320,
                  .session = 320});
  processes_.Add(
      {.pid = 330, .name = "sleep", .directory = "/tmp", .parent = 1});
  processes_.Add(
      {.pid = 83, .name = "sleep", .directory = kOtherLane, .parent = 320});
  ExpectAllowed("kill 310");
  ExpectAllowed("kill 321");
  ExpectAllowed("kill 83");
  ExpectRefused("kill 330", "/tmp");
}

TEST_F(KillRulesTest, AWorkerIsItsStartersAndWhatItRunsIsItsOwn) {
  // Started by the caller, and by a script of the caller.
  processes_.Add({.pid = 80,
                  .name = "claude",
                  .directory = kOtherLane,
                  .parent = kCaller});
  processes_.Add(
      {.pid = 81, .name = "bazel", .directory = kOtherLane, .parent = 80});
  processes_.Add({.pid = 82,
                  .name = "sleep",
                  .directory = kOtherLane,
                  .parent = 81,
                  .session = 81});
  processes_.Add({.pid = 90,
                  .name = "python3",
                  .directory = kOtherLane,
                  .parent = kCaller});
  processes_.Add(
      {.pid = 91, .name = "claude", .directory = kOtherLane, .parent = 90});
  processes_.Add(
      {.pid = 92, .name = "bazel", .directory = kOtherLane, .parent = 91});
  for (std::string_view command : {"kill 80", "kill 90", "kill 91"}) {
    ExpectAllowed(command);
  }
  for (std::string_view command : {"kill 81", "kill 82", "kill 92"}) {
    ExpectRefused(command, "lane-9");
  }
}

TEST_F(KillRulesTest, AnAgentThatStartedTheCallerIsNotItsOwn) {
  processes_.Add(
      {.pid = 85, .name = "claude", .directory = kMain, .parent = 1});
  processes_.Add(
      {.pid = 86, .name = "claude", .directory = kOtherLane, .parent = 85});
  processes_.Add({.pid = 87,
                  .name = "bash_guard",
                  .directory = kLane,
                  .parent = 86,
                  .session = 86});
  self_ = 87;
  ExpectAllowed("kill 86");
  ExpectRefused("kill 85");
}

// Several agents run in panes of one terminal, whose session they share.
TEST_F(KillRulesTest, AnAgentOfTheSameTerminalIsAnother) {
  for (std::string_view line :
       {"claude", "/x/share/claude/versions/2.1.316 --resume x"}) {
    processes_.Add({.pid = 10, .name = "tmux", .directory = "/", .parent = 1});
    processes_.Add({.pid = 11,
                    .name = "claude",
                    .directory = kLane,
                    .parent = 10,
                    .session = 10,
                    .command_line = line});
    processes_.Add({.pid = 12,
                    .name = "bash_guard",
                    .directory = kLane,
                    .parent = 11,
                    .session = 10});
    processes_.Add(
        {.pid = 13, .name = "sleep", .directory = "/tmp", .parent = 11});
    processes_.Add({.pid = 21,
                    .name = "claude",
                    .directory = kOtherLane,
                    .parent = 10,
                    .session = 10,
                    .command_line = line});
    processes_.Add(
        {.pid = 22, .name = "bazel", .directory = kOtherLane, .parent = 21});
    self_ = 12;
    ExpectAllowed("kill 13");
    ExpectRefused("kill 21", "lane-9");
    ExpectRefused("kill 22", "lane-9");
  }
}

// A person ran the hook in a terminal.
TEST_F(KillRulesTest, WithNoAgentAboveTheTerminalsProcessesAreNobodys) {
  processes_.Add({.pid = 70, .name = "bash", .directory = "/tmp", .parent = 1});
  processes_.Add({.pid = 71,
                  .name = "bash_guard",
                  .directory = kLane,
                  .parent = 70,
                  .session = 70});
  processes_.Add(
      {.pid = 72, .name = "sleep", .directory = "/tmp", .parent = 70});
  processes_.Add(
      {.pid = 73, .name = "claude", .directory = kOtherLane, .parent = 70});
  processes_.Add(
      {.pid = 75, .name = "sleep", .directory = kLane, .parent = 70});
  self_ = 71;
  ExpectAllowed("kill 75");
  for (std::string_view command :
       {"kill 72", "kill 73", "kill 70", "kill 4242"}) {
    ExpectRefused(command);
  }
  // Below a shell that leads no session, what that shell started is its own.
  processes_.Add({.pid = 74,
                  .name = "bash",
                  .directory = "/tmp",
                  .parent = 70,
                  .session = 70});
  processes_.Add({.pid = 71,
                  .name = "bash_guard",
                  .directory = kLane,
                  .parent = 74,
                  .session = 70});
  processes_.Add({.pid = 76,
                  .name = "sleep",
                  .directory = "/tmp",
                  .parent = 74,
                  .session = 70});
  ExpectAllowed("kill 76");
  ExpectRefused("kill 72", "/tmp");
}

TEST_F(KillRulesTest, AHookWhoseParentIsGoneOwnsNoProcess) {
  processes_.Add(
      {.pid = 78, .name = "sleep", .directory = "/tmp", .parent = 1});
  self_ = 77;
  for (pid_t parent : {0, 9999}) {
    processes_.Add({.pid = 77,
                    .name = "bash_guard",
                    .directory = kLane,
                    .parent = parent});
    ExpectRefused("kill 78");
  }
  self_ = 79;  // and it has no entry itself
  ExpectUnread("kill 78");
}

TEST_F(KillRulesTest, WhatASessionOfClaudeCodeStartedIsItsOwnInEveryLane) {
  processes_.Add({.pid = 400,
                  .name = "land",
                  .directory = kOtherLane,
                  .launched_by = "one"});
  processes_.Add({.pid = 402,
                  .name = "bazel",
                  .directory = kOtherLane,
                  .parent = 1,
                  .launched_by = "one"});
  processes_.Add({.pid = 420,
                  .name = "land",
                  .directory = kOtherLane,
                  .launched_by = "two"});
  processes_.Add(
      {.pid = 430, .name = "land", .directory = kOtherLane, .launched_by = ""});
  // Whose directory it is, is not asked.
  processes_.Add(
      {.pid = 450, .name = "land", .directory = "", .launched_by = "one"});
  ExpectRefused("kill 400", "lane-9");
  auto run_by = [&](std::string_view session) {
    processes_.Add({.pid = kHook,
                    .name = "bash_guard",
                    .directory = kLane,
                    .parent = kCaller,
                    .session = kCaller,
                    .launched_by = session});
  };
  run_by("one");
  for (std::string_view command : {"kill 400", "kill 402", "kill 450"}) {
    ExpectAllowed(command);
  }
  for (std::string_view command : {"kill 420", "kill 430", "kill 4242"}) {
    ExpectRefused(command, "lane-9");
  }
  run_by("");
  ExpectRefused("kill 430", "lane-9");
}

TEST_F(KillRulesTest, AProcessThatCannotBeReadIsTakenForAnothers) {
  processes_.Add({.pid = 350, .name = "sleep", .directory = ""});
  ExpectUnread("kill 350");
  processes_.Add({.pid = 351, .name = "sleep", .directory = kLane});
  processes_.Write(351, "stat", "garbled\n");
  ExpectRefused("kill 351", "is garbled");
  // Its name, for the message, and as what pkill compares.
  processes_.Break(kForeign, "comm");
  ExpectUnread("kill 4242");
  ExpectUnread("pkill sleep");
}

TEST_F(KillRulesTest, AnOrphanMayBeStoppedAndTheAgentIsTold) {
  // Its session leader is gone; init has it; a subreaper has it.
  processes_.Add({.pid = 501,
                  .name = "bash",
                  .directory = kQuietLane,
                  .parent = 1,
                  .session = 499});
  processes_.Add({.pid = 500,
                  .name = "loop",
                  .directory = kQuietLane,
                  .parent = 501,
                  .session = 499});
  processes_.Add(
      {.pid = 510, .name = "loop", .directory = kQuietLane, .parent = 1});
  processes_.Add(
      {.pid = 520, .name = "systemd", .directory = "/", .parent = 1});
  processes_.Add(
      {.pid = 521, .name = "loop", .directory = kQuietLane, .parent = 520});
  processes_.Add({.pid = 522, .name = "init", .directory = "/", .parent = 1});
  processes_.Add(
      {.pid = 523, .name = "loop", .directory = kQuietLane, .parent = 522});
  for (const auto &[command, says] :
       std::vector<std::pair<std::string_view, std::string_view>>{
           {"kill 500", "session leader 499 is gone"},
           {"kill 510", "reparented to init"},
           {"kill 521", "subreaper (systemd 520)"},
           {"kill 523", "subreaper (init 522)"}}) {
    GuardVerdict verdict = Judge(command);
    EXPECT_THAT(RulesOf(verdict), IsEmpty());
    EXPECT_THAT(verdict.context,
                AllOf(HasSubstr(command.substr(command.find(' ') + 1)),
                      HasSubstr("(loop, owner lane-11)"), HasSubstr(says)));
  }
  user_ = syscalls::getuid() + 1;
  ExpectRefused("kill 510", "lane-11");
}

TEST_F(KillRulesTest, ALiveRunIsNoOrphan) {
  // Its parent is alive.
  processes_.Add(
      {.pid = 603, .name = "bash", .directory = kQuietLane, .parent = 1});
  processes_.Add({.pid = 602,
                  .name = "mytool",
                  .directory = kQuietLane,
                  .parent = 603,
                  .session = 603});
  processes_.Add(
      {.pid = 600, .name = "mytool", .directory = kQuietLane, .parent = 1});
  processes_.Add({.pid = 590, .name = "mytool", .directory = kLane});
  // A daemon, which is no run of ours.
  processes_.Add({.pid = 560, .name = "cron", .directory = "/", .parent = 1});
  GuardVerdict verdict = Judge("pkill mytool");
  ASSERT_EQ(verdict.refusals.size(), 1);
  EXPECT_THAT(verdict.refusals[0].text(),
              AllOf(HasSubstr("602 ("), Not(HasSubstr("600 ("))));
  EXPECT_THAT(verdict.context, IsEmpty());
  ExpectRefused("kill 560", "no lane");
  // What cannot be read may be an agent.
  processes_.Add({.pid = 610,
                  .name = "loop",
                  .directory = kQuietLane,
                  .parent = 1,
                  .session = 611});
  processes_.Add(
      {.pid = 611, .name = "bash", .directory = kQuietLane, .parent = 1});
  ExpectAllowed("kill 610");
  processes_.Write(611, "stat", "garbled\n");
  ExpectUnread("kill 610");
}

TEST_F(KillRulesTest, WithAnAgentInItsSessionARunIsNoOrphan) {
  for (std::string_view line :
       {"claude",
        "node /usr/lib/node_modules/@anthropic-ai/claude-code/cli.js"}) {
    processes_.Add({.pid = 531,
                    .name = "node",
                    .directory = "/tmp",
                    .parent = 1,
                    .command_line = line});
    processes_.Add({.pid = 530,
                    .name = "loop",
                    .directory = kQuietLane,
                    .parent = 1,
                    .session = 531});
    ExpectRefused("kill 530", "lane-11");
  }
}

// The shell of each command leads its own session, so a run in the background
// loses its parent while its agent goes on.
TEST_F(KillRulesTest, WithAnAgentInItsLaneARunIsNoOrphan) {
  processes_.Add(
      {.pid = 721, .name = "java", .directory = kQuietLane, .parent = 1});
  // A test of Bazel, below its server.
  processes_.Add({.pid = 722,
                  .name = "bash",
                  .directory = "/out/base/sandbox/9/execroot",
                  .parent = 721,
                  .session = 721});
  // An entry that is half gone.
  processes_.Write(730, "cmdline", "claude");
  ExpectAllowed("kill 721");
  processes_.Add(
      {.pid = 720, .name = "claude", .directory = kQuietLane, .parent = 1});
  ExpectRefused("kill 720", "lane-11");
  ExpectRefused("kill 721", "lane-11");
  ExpectRefused("kill 722", "lane-11");
  // An agent of the main checkout with a shell in the lane.
  processes_.Add(
      {.pid = 720, .name = "claude", .directory = kMain, .parent = 1});
  ExpectAllowed("kill 721");
  processes_.Add(
      {.pid = 723, .name = "bash", .directory = kQuietLane, .parent = 720});
  ExpectRefused("kill 721", "lane-11");
}

TEST_F(KillRulesTest, ATestBelowTheCallersBazelServerIsItsOwn) {
  processes_.Add({.pid = 760, .name = "java", .directory = kLane, .parent = 1});
  processes_.Add({.pid = 761,
                  .name = "bash",
                  .directory = "/out/base/sandbox/9/execroot",
                  .parent = 760,
                  .session = 760});
  ExpectAllowed("kill 761");
}

// NOLINTEND(cppcoreguidelines-avoid-magic-numbers)
}  // namespace
}  // namespace dcfs
