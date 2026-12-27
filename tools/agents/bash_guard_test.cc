// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/bash_guard.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "groundrules/refusal.h"
#include "gtest/gtest.h"
#include "tools/agents/agent_checkout.h"
#include "tools/agents/guard_cases_testonly.h"
#include "tools/agents/process_table.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr std::string_view kPkillSelf = "docs/rules/agents/no-pkill-self.md";
constexpr std::string_view kLaneRule = "docs/rules/agents/cd-into-lane.md";
constexpr std::string_view kRunFast = "docs/rules/process/no-bazel-run-fast.md";
constexpr std::string_view kResetHard =
    "docs/rules/process/no-reset-hard-dirty.md";
constexpr std::string_view kPipe = "docs/rules/process/no-pipe-bazel.md";
constexpr std::string_view kDirectTest =
    "docs/rules/process/no-direct-test-run.md";
constexpr std::string_view kKill = "docs/rules/process/kill-only-your-own.md";
constexpr std::string_view kSed = "docs/rules/agents/no-sed-in-place.md";
constexpr std::string_view kSkippedHook =
    "docs/rules/process/no-commit-no-verify.md";
constexpr std::string_view kStash = "docs/rules/process/name-the-stash.md";

// The start of a long command that a failure shows.
constexpr size_t kShown = 80;

struct Session {
  std::string_view project = kLane;
  bool is_dirty = false;
};

// Judges, in one process table, what the hook is given.
class BashGuardTest : public testing::Test {
 protected:
  GuardVerdict JudgeInput(std::string_view input, const Session &session = {}) {
    ProcessTable table = processes_.Table();
    return JudgeHookInput(input, {.project = session.project,
                                  .home = kHome,
                                  .processes = table,
                                  .is_dirty = [&](const std::string &tree) {
                                    asked_.push_back(tree);
                                    return session.is_dirty;
                                  }});
  }

  GuardVerdict Judge(const HookCall &call, const Session &session = {}) {
    return JudgeInput(HookInput(call), session);
  }

  // The rules that refuse `call`.
  std::vector<std::string> Rules(const HookCall &call,
                                 const Session &session = {}) {
    return RulesOf(Judge(call, session));
  }

  FakeProcesses processes_;
  // The trees that the guard asked about.
  std::vector<std::string> asked_;
};

struct RefusedCase {
  std::string_view command;
  std::string_view rule;
};

// Commands that break a rule, run in a lane whose tree has changes; those that
// break kLane run in the main checkout.
const std::vector<RefusedCase> &RefusedCases() {
  static const absl::NoDestructor<std::vector<RefusedCase>> kCases({
      {.command = "pkill -f bazel", .rule = kPkillSelf},
      {.command = "pgrep -fa 'bazel test'", .rule = kPkillSelf},
      {.command = "pkill -9 -f dcfs_test", .rule = kPkillSelf},
      {.command = "cd lane && pkill --full foo", .rule = kPkillSelf},
      {.command = R"(pkill -f "bazel.*server")", .rule = kPkillSelf},
      {.command = "pgrep -f -u russ bazel", .rule = kPkillSelf},
      {.command = "bazel test //dcfs:foo_test", .rule = kLaneRule},
      {.command = "cd /home/test/dircachefs && bazel build //...",
       .rule = kLaneRule},
      {.command = "cd ~/dircachefs && bazel shutdown", .rule = kLaneRule},
      {.command = "bazel --output_base=/x test //dcfs:foo_test",
       .rule = kLaneRule},
      {.command = "bazel run --config=fast //tools:format", .rule = kRunFast},
      {.command = "bazel run //tools:format --config fast", .rule = kRunFast},
      {.command = "bazel --output_base=/x run --config=fast //tools:x",
       .rule = kRunFast},
      {.command = "bazel run --config=agent --config=fast //tools:x",
       .rule = kRunFast},
      {.command = "git reset --hard", .rule = kResetHard},
      {.command = "git reset --hard origin/main", .rule = kResetHard},
      {.command = "git -C /x reset --hard HEAD~1", .rule = kResetHard},
      {.command = "git reset -q --hard HEAD", .rule = kResetHard},
      {.command = "git add -A && git reset --hard", .rule = kResetHard},
      {.command = "git clean -fd && git reset --hard", .rule = kResetHard},
      {.command = "git merge topic && git reset --hard", .rule = kResetHard},
      {.command = "bazel test //x | tail -1 && git commit -m x", .rule = kPipe},
      {.command = "bazel build //x 2>&1 | tail -20 && ls", .rule = kPipe},
      {.command = "bazel test //... | grep FAIL && echo hi", .rule = kPipe},
      {.command = "bazel build //x | head -5 && ls", .rule = kPipe},
      {.command = "bazel test //x | tail -1 && ls || echo failed",
       .rule = kPipe},
      {.command = "cd x && bazel test //x | tail -1 && git commit -m x",
       .rule = kPipe},
      {.command = "bazel test //x | tail -1 &&\n git commit -m x",
       .rule = kPipe},
      {.command = "set +o pipefail; bazel test //x | tail -1 && ls",
       .rule = kPipe},
      {.command =
           "set -o pipefail; set +o pipefail; bazel test //x | tail && ls",
       .rule = kPipe},
      {.command = "bazel test //x | tail -1 || echo failed && ls",
       .rule = kPipe},
      {.command = "grep -v '|' log; bazel test //x | tail -1 && ls",
       .rule = kPipe},
      {.command = "bazel build //x | grep '&&' && ls", .rule = kPipe},
      {.command = R"(bazel test //x | tail -1 && \
 git commit -m x)",
       .rule = kPipe},
      {.command = "FOO=1 bazel test //x |& tail -3 && ls", .rule = kPipe},
      {.command = "bazelisk test //x | tail -1 && ls", .rule = kPipe},
      // A test run outside Bazel (F796: api_credit_test wrote the real ledger).
      {.command = "python3 tools/agents/api_credit_test.py",
       .rule = kDirectTest},
      {.command = "python3 -I tools/agents/api_credit_test.py",
       .rule = kDirectTest},
      {.command = "python tools/x_test.py --verbose", .rule = kDirectTest},
      {.command = "cd tools/agents && python3 api_credit_test.py",
       .rule = kDirectTest},
      {.command = "FOO=1 python3 -u tools/x_test.py", .rule = kDirectTest},
      {.command = R"(bash -c "python3 tools/x_test.py")", .rule = kDirectTest},
      {.command = R"(eval "python3 tools/x_test.py")", .rule = kDirectTest},
      {.command = "python3 -W ignore tools/x_test.py", .rule = kDirectTest},
      {.command = "python3 tools/x_test.py | tail -3", .rule = kDirectTest},
      {.command = "python3 -m unittest tools.agents.api_credit_test",
       .rule = kDirectTest},
      {.command = "python3 -m pytest tools/x_test.py", .rule = kDirectTest},
      {.command = "pytest tools/agents/x_test.py", .rule = kDirectTest},
      {.command = "./bazel-bin/tools/format_test", .rule = kDirectTest},
      {.command = "bazel-bin/dcfs/foo_test --gtest_filter=A.B",
       .rule = kDirectTest},
      {.command = "/home/test/dircachefs/bazel-bin/dcfs/foo_test",
       .rule = kDirectTest},
      {.command = "bash test/qemu/foo_test.sh", .rule = kDirectTest},
      {.command = "sh tools/x_test.sh", .rule = kDirectTest},
      {.command = "./tools/x_test.py", .rule = kDirectTest},
      {.command = "time python3 tools/x_test.py", .rule = kDirectTest},
      {.command = "nohup python3 tools/x_test.py &", .rule = kDirectTest},
      {.command = "true && env FOO=1 python3 tools/x_test.py",
       .rule = kDirectTest},
      // A process that belongs to another lane.
      {.command = "kill 4242", .rule = kKill},
      {.command = "pkill sleep", .rule = kKill},
      // An edit in place, in each way GNU sed takes the option.
      {.command = "sed -i s/a/b/ x.cc", .rule = kSed},
      {.command = "sed -i.bak s/a/b/ x.cc", .rule = kSed},
      {.command = "sed -i_x s/a/b/ x.cc", .rule = kSed},
      {.command = "sed --in-place s/a/b/ x.cc", .rule = kSed},
      {.command = "sed --in-place=.bak s/a/b/ x.cc", .rule = kSed},
      {.command = "sed --in-pl s/a/b/ x.cc", .rule = kSed},
      {.command = "sed -Ei s/a/b/ x.cc", .rule = kSed},
      {.command = "sed s/a/b/ x.cc -i", .rule = kSed},
      {.command = "sed -e s/a/b/ -i x.cc", .rule = kSed},
      {.command = "/usr/bin/sed -i s/a/b/ x.cc", .rule = kSed},
      {.command = "git status && sed -i '' /dev/null", .rule = kSed},
      {.command = "git status; sed -i.bak '' /dev/null || true", .rule = kSed},
      {.command = "for f in a b; do sed -i s/a/b/ $f; done", .rule = kSed},
      {.command = "LC_ALL=C timeout 5 sed -i s/a/b/ x.cc", .rule = kSed},
      {.command = "grep -l a *.cc | xargs -n 1 sed -i s/a/b/", .rule = kSed},
      {.command = "find . -name '*.cc' -exec sed -i s/a/b/ {} +", .rule = kSed},
      {.command = R"(find . -exec grep -q a {} \; -exec sed -i s/a/b/ {} \;)",
       .rule = kSed},
      {.command = "bash -c 'sed -i s/a/b/ x.cc'", .rule = kSed},
      // Behind a here-document, whose body is no command.
      {.command = R"(python3 -I - <<'EOF'
print("it's")
EOF
sed -i s/a/b/ x.cc)",
       .rule = kSed},
      {.command = "cat <<EOF\nx\nEOF\nsed -i.x 2>/dev/null </dev/null; :",
       .rule = kSed},
      {.command = R"(cat <<-"E F" >out
	it's
	E F
sed -i s/a/b/ x.cc)",
       .rule = kSed},
      {.command = R"(cat <<A - << \B
(
A
)
B
sed -i s/a/b/ x.cc)",
       .rule = kSed},
      {.command = "cat <<EOF; sed -i s/a/b/ x.cc\nx\nEOF", .rule = kSed},
      // A commit without its hook, in each way git takes the option.
      {.command = "git commit --no-verify -m x", .rule = kSkippedHook},
      {.command = "git commit -m x --no-verify", .rule = kSkippedHook},
      {.command = "git commit --no-veri -m x", .rule = kSkippedHook},
      {.command = "git commit -n -m x", .rule = kSkippedHook},
      {.command = "git commit -anm x", .rule = kSkippedHook},
      {.command = "git commit --amend -qn", .rule = kSkippedHook},
      {.command = "git commit -S -n -m x", .rule = kSkippedHook},
      {.command = "git commit -uno -n -m x", .rule = kSkippedHook},
      {.command = "git commit --message x -n", .rule = kSkippedHook},
      {.command = "git commit --message=x -n", .rule = kSkippedHook},
      {.command = "git -C /abs -c user.name=x commit -n -F msg",
       .rule = kSkippedHook},
      {.command = "git merge --no-verify topic", .rule = kSkippedHook},
      {.command = "git add x && GIT_EDITOR=true timeout 5 git commit -n",
       .rule = kSkippedHook},
      {.command = "bash -c 'git commit -n -m x'", .rule = kSkippedHook},
      {.command = "git commit -m '' -n", .rule = kSkippedHook},
      {.command = "echo x | xargs git commit -n -m", .rule = kSkippedHook},
      {.command = "git commit -F - --no-verify <<'EOF'\nit's\nEOF",
       .rule = kSkippedHook},
      // The stash entry that happens to be the newest.
      {.command = "git stash drop", .rule = kStash},
      {.command = "git stash pop", .rule = kStash},
      {.command = "git stash pop --index -q", .rule = kStash},
      {.command = "git -C /abs stash drop --quiet", .rule = kStash},
      {.command = "cd x && GIT_PAGER=cat timeout 5 git stash pop",
       .rule = kStash},
      {.command = "bash -c 'git stash drop'", .rule = kStash},
      // A stash that failed, or that had nothing to save, leaves an older entry
      // under the number.
      {.command = "git stash push x.cc; git stash drop stash@{0}",
       .rule = kStash},
      {.command = "git stash\ngit stash pop stash@{0}", .rule = kStash},
      {.command = "git stash -u && git stash pop 0", .rule = kStash},
      {.command = "git stash save x && make && git stash drop 'stash@{0}'",
       .rule = kStash},
      {.command = "bash -c 'git stash && git stash pop 0'", .rule = kStash},
      // Beside a comment, which ends with its line, and a `#` that begins none.
      {.command = "ls # note\nsed -i s/a/b/ x.cc", .rule = kSed},
      {.command = "ls # it's\nsed -i s/a/b/ x.cc", .rule = kSed},
      {.command = "# it's <<EOF\ncat <<EOF\nit's\nEOF\nsed -i s/a/b/ x.cc",
       .rule = kSed},
      {.command = "ls;# note\nsed -i s/a/b/ x.cc", .rule = kSed},
      {.command = "echo a#b && sed -i s/a/b/ x.cc", .rule = kSed},
      {.command = "echo $# && sed -i s/a/b/ x.cc", .rule = kSed},
      {.command = R"(echo a\
#b && sed -i s/a/b/ x.cc)",
       .rule = kSed},
      {.command = R"(echo a\;#b && sed -i s/a/b/ x.cc)", .rule = kSed},
      // Beside a redirect that touches another operator.
      {.command = "diff <(sed -i s/a/b/ x.cc) y", .rule = kSed},
      {.command = "ls | tee >(sed -i s/a/b/ x.cc)", .rule = kSed},
      {.command = "ls > >(sed -i s/a/b/ x.cc)", .rule = kSed},
      {.command = "cat < <(sed -i s/a/b/ x.cc)", .rule = kSed},
      {.command = "diff <(cat <(ls) (ls); sed -i s/a/b/ x.cc) y", .rule = kSed},
      {.command = "diff <(ls) <(ls); sed -i s/a/b/ x.cc", .rule = kSed},
      // Which leaves the command around it whole.
      {.command = "bazel test //x <(ls) | tail -5 && git push", .rule = kPipe},
      {.command = "bazel test //x | tail -5 >(tee x) && git push",
       .rule = kPipe},
      {.command = "bazel test //x | grep -f <(ls | cat) && git push",
       .rule = kPipe},
      {.command = "(bazel test //x | tail -5 <(ls)) &&\n git push",
       .rule = kPipe},
      {.command = "diff <(bazel test //x | tail && ls) y", .rule = kPipe},
      {.command = "ls\n>x sed -i s/a/b/ x.cc", .rule = kSed},
      {.command = "(ls)>x sed; (ls)&>x; sed -i s/a/b/ x.cc", .rule = kSed},
      // Behind a word or a program that hides the command.
      {.command = "if true; then python3 x_test.py; fi", .rule = kDirectTest},
      {.command = "while :; do bazel test //x | tail -1 && ls; done",
       .rule = kPipe},
      {.command = "nice pkill -f bazel", .rule = kPkillSelf},
      {.command = "setsid git reset --hard", .rule = kResetHard},
      // In each way the shell writes the words.
      {.command = "sed\t-i s/a/b/ x.cc", .rule = kSed},
      {.command = "sed\r-i s/a/b/ x.cc", .rule = kSed},
      {.command = R"(s"ed" -i s/a/b/ x.cc)", .rule = kSed},
      {.command = R"(echo "a\"" "\\" '\' && sed -i s/a/b/ x.cc)", .rule = kSed},
      {.command = "echo \"2\">x && sed -i s/a/b/ x.cc", .rule = kSed},
      {.command = "ls>x && sed -i s/a/b/ x.cc", .rule = kSed},
      {.command = "env - sed -i s/a/b/ x.cc", .rule = kSed},
      {.command = "flock /tmp/x sed -i s/a/b/ x.cc", .rule = kSed},
      {.command = "flock /tmp/x --command 'sed -i s/a/b/ x.cc'", .rule = kSed},
      {.command = "bash --norc -c 'sed -i s/a/b/ x.cc'", .rule = kSed},
      // Behind an option of the program.
      {.command = "bazel --batch run --config=fast //x", .rule = kRunFast},
      {.command = "bazel --nobatch run --config=fast //x", .rule = kRunFast},
      {.command = "bazel --bazelrc x run --config=fast //x", .rule = kRunFast},
      {.command = "set -e pipefail; bazel test //x | tail && ls",
       .rule = kPipe},
      {.command = "set foo pipefail; bazel test //x | tail && ls",
       .rule = kPipe},
      {.command = "python3 --check-hash-based-pycs never x_test.py",
       .rule = kDirectTest},
      {.command = "python3 --help x_test.py", .rule = kDirectTest},
      {.command = "python3 -m tools.x_test", .rule = kDirectTest},
      {.command = "python3 -Wignore x_test.py", .rule = kDirectTest},
      {.command = "python3 -- x_test.py", .rule = kDirectTest},
      {.command = "git --no-pager stash drop", .rule = kStash},
      {.command = "ls &&>x sed -i s/a/b/ x.cc", .rule = kSed},
  });
  return *kCases;
}

TEST_F(BashGuardTest, ACommandThatBreaksARuleIsRefusedForIt) {
  for (const RefusedCase &refused : RefusedCases()) {
    SCOPED_TRACE(refused.command);
    std::string_view directory = refused.rule == kLaneRule ? kMain : kLane;
    GuardVerdict verdict =
        Judge({.command = refused.command, .directory = directory},
              {.is_dirty = true});
    EXPECT_THAT(RulesOf(verdict), Contains(refused.rule));
    EXPECT_THAT(verdict.context, IsEmpty());
    for (const Refusal &refusal : verdict.refusals) {
      EXPECT_THAT(refusal.text(),
                  AllOf(HasSubstr("; fix: "), HasSubstr(refusal.rule())));
    }
  }
}

struct AllowedCase {
  std::string_view command;
  bool is_dirty = false;
};

// The nearest commands that break no rule.
const std::vector<AllowedCase> &AllowedCases() {
  static const absl::NoDestructor<std::vector<AllowedCase>> kCases({
      {.command = R"(pgrep -f '^bazel\(name\)')"},
      {.command = "pkill -f 'ba[z]el'"},
      {.command = "pkill bazel"},
      // The body of a here-document is text, also with an apostrophe in it.
      {.command = "cat >x <<'EOF'\nsed -i it's s/a/b/ x.cc\nEOF\ngit status"},
      {.command = "cat <<EOF\nsed -i s/a/b/ x.cc\n EOF\nEOF"},
      // What only looks like one, and one that does not end.
      {.command = "cat <<<EOF\nls"},
      {.command = "echo '<<EOF'\nls"},
      {.command = "cat <<EOF\nsed -i s/a/b/ x.cc"},
      {.command = "echo $((1<<2))"},
      {.command = "pgrep -u russ bazel"},
      {.command = "pgrep -f '('"},
      {.command = "echo pkill -f bazel"},
      {.command = R"(pkill -f "bazel)"},
      {.command = "kill 1234"},
      {.command = "bazel test //dcfs:foo_test"},
      {.command = "cd /home/test/dircachefs/lanes/lane-8 && bazel test "
                  "//dcfs:foo_test"},
      {.command = "cd /home/test/dircachefs/lanes/lane-3 && bazel build //x"},
      {.command = "cd /tmp/wt && bazel build //x"},
      {.command = R"(cd "$SOMEWHERE" && bazel build //x)"},
      {.command = "bazel test --config=fast //tools/..."},
      {.command = "bazel build --config=fast //..."},
      {.command = "bazel run //tools:format"},
      {.command = "bazel run //tools:test_first_tool -- --first=a --last=b "
                  "--bazel_flag=--config=fast"},
      {.command = "git reset --hard"},
      {.command = "git reset --soft HEAD~1", .is_dirty = true},
      {.command = "git reset HEAD file", .is_dirty = true},
      {.command = "git stash && git reset --hard", .is_dirty = true},
      {.command = "git commit -am x && git reset --hard HEAD~1",
       .is_dirty = true},
      {.command = "if git stash && git reset --hard; then :; fi",
       .is_dirty = true},
      {.command = "git status", .is_dirty = true},
      {.command = "bazel test //x | tail -1"},
      {.command =
           "cd /home/test/dircachefs/lanes/lane-8 && bazel test //x | tail -1"},
      {.command = "echo a && bazel info | tail -1"},
      {.command =
           "set -o pipefail && bazel test //x | tail -1 && git commit -m x"},
      {.command = "set -eo pipefail; bazel test //x | tail -1 && ls"},
      {.command = "bazel test //x && git commit -m x"},
      {.command = "bazel test //x > /tmp/log 2>&1 && tail -5 /tmp/log"},
      {.command = "bazel test //x | tee /tmp/log && ls"},
      {.command = "bazel test //x | tail -1 || echo failed"},
      {.command = "bazel test //x | tail -1; git commit -m x"},
      {.command = "bazel test //x | tail -1; a && b"},
      {.command = "bazel test //x | tail -1\nls && ls"},
      {.command = "bazel test //x | tail -1 & ls && ls"},
      {.command = "set -euo pipefail; bazel test //x | tail -1 && ls"},
      {.command = "bazel test //x '|' tail -1 && ls"},
      {.command = R"(bazel test //x "|" grep -1 && ls)"},
      {.command = "echo ';' && git reset --hard"},
      {.command = "bazel test //x | tail -1\ngit commit -m x"},
      {.command = "cat log | grep bazel && ls"},
      {.command = "git log | head -3 && ls"},
      {.command = "cat <<EOF\nbazel test //x | tail -1 && ls\nEOF"},
      {.command = ""},
      {.command = "bazel test //x >| .review/x.log 2>&1"},
      {.command = "true && > .review/x"},
      {.command = "echo hi | cat"},
      // Unparseable commands are allowed.
      {.command = "python3 'tools/x_test.py"},
      {.command = "cat <<EOF\npython3 tools/x_test.py\nEOF"},
      // A sh -c or eval script is checked as commands; a clean one is allowed.
      {.command = R"(bash -c "cat docs/x.md")"},
      {.command = "eval ls docs"},
      // A test file is read, edited and committed freely; only running it
      // outside Bazel is refused.
      {.command = "cat tools/agents/api_credit_test.py"},
      {.command = "grep -n def tools/agents/api_credit_test.py"},
      {.command = "git add tools/x_test.py && git commit -m x"},
      {.command = "wc -l tools/x_test.py"},
      {.command = "ls bazel-bin/tools/format_test"},
      {.command = "echo python3 tools/x_test.py"},
      {.command = "python3 -I tools/agents/api_credit.py report"},
      {.command = "python3 -I tools/repo_shape.py"},
      {.command = "python3 tools/gen_test_data.py"},
      {.command = "python3 -c 'print(1)'"},
      {.command = "python3 -m json.tool x.json"},
      {.command = "python3 -I tools/agents/dashboard_lanes.py stop"},
      {.command = "bazel test //tools/agents:api_credit_test"},
      {.command = "bazel run //tools:test_first_tool -- --first=a"},
      // sed that writes no file is the permission check's to judge, and a
      // word that only looks like the option is none.
      {.command = "sed -n 1,5p x.cc"},
      {.command = "sed -e -i x.cc"},
      {.command = "sed -ne -i x.cc"},
      {.command = "sed -f -i x.cc"},
      {.command = "sed -fi x.cc"},
      {.command = "sed --expression -i x.cc"},
      {.command = "sed -n -- -i"},
      {.command = "grep -i sed x.cc"},
      {.command = "echo sed -i x.cc"},
      {.command = "git commit -m 'no sed -i here'"},
      {.command = "ls | xargs grep -i sed"},
      {.command = "find . -name sed -exec grep -i a {} +"},
      {.command = R"(find . -exec sed -n 1p {} \; -iname x)"},
      {.command = "cat <<EOF\nsed -i s/a/b/ x.cc\nEOF"},
      // A comment is no command.
      {.command = "ls # sed -i s/a/b/ x.cc"},
      {.command = "# sed -i s/a/b/ x.cc\nls"},
      {.command = "ls && # sed -i s/a/b/ x.cc\n  # sed -i s/a/b/ x.cc\nls"},
      // A commit whose hook runs: the option's letters in a value, a path or
      // another option.
      {.command = "git commit -m 'no --no-verify and no -n'"},
      {.command = "git commit -m --no-verify"},
      {.command = "git commit -m -n"},
      {.command = "git commit -am -n"},
      {.command = "git commit -mn"},
      {.command = "git commit --message -n"},
      {.command = "git commit --author -n -m x"},
      {.command = "git commit -uno -m x"},
      {.command = "git commit -Sn -m x"},
      {.command = "git commit -m x -- -n"},
      {.command = "git commit --no-edit --amend"},
      {.command = "git commit --no-verbose -m x"},
      {.command = "git commit --verify -m x"},
      // -n is another option elsewhere: no diffstat, a count, a dry run.
      {.command = "git merge -n topic"},
      {.command = "git log -n 3 -- commit"},
      {.command = "git clean -n"},
      {.command = "echo git commit --no-verify"},
      // A stash entry that is named, and what drops none.
      {.command = "git stash drop stash@{2}"},
      {.command = "git stash pop --index 'stash@{0}'"},
      {.command = "git stash drop -q 1"},
      {.command = R"(git stash pop "stash@{$n}")"},
      {.command = "git stash list; git stash drop stash@{1}"},
      {.command = "git stash drop stash@{1}; git stash push x.cc"},
      {.command = "git stash && git stash list"},
      {.command = "git stash push -m pop"},
      {.command = "git stash apply"},
      {.command = "git log -- stash pop"},
      {.command = "echo git stash drop"},
      {.command = "bash tools/x.sh"},
      {.command = "bash -x tools/x.sh"},
      {.command = "git commit --no-verifying -m x"},
      {.command = "bazel --nobatch"},
      {.command = "bazel run --config agent //x"},
      {.command = "python3 -W"},
      // No rule guards Bazel's cache: a write costs a rebuild.
      {.command = "cat ~/.cache/bazel/_bazel_russ/abc/x"},
      {.command = "cat bazel-testlogs/tools/foo_test/test.log"},
      {.command = "grep -r foo bazel-testlogs/"},
      {.command = "find ~/.cache/bazel -name x"},
      {.command = "cd ~/.cache/bazel && ls"},
      {.command = "bash -c 'cat ~/.cache/bazel/x'"},
      {.command = "rm ~/.cache/bazel/x"},
      {.command = "echo x > ~/.cache/bazel/y"},
  });
  return *kCases;
}

TEST_F(BashGuardTest, ACommandThatBreaksNoRuleIsAllowed) {
  for (const AllowedCase &allowed : AllowedCases()) {
    SCOPED_TRACE(allowed.command);
    EXPECT_THAT(
        Rules({.command = allowed.command}, {.is_dirty = allowed.is_dirty}),
        IsEmpty());
  }
}

TEST_F(BashGuardTest, ACommandThatBreaksTwoRulesIsRefusedForBoth) {
  EXPECT_THAT(
      Rules({.command = "cd /home/test/dircachefs && bazel run --config=fast "
                        "//x"}),
      ElementsAre(kRunFast, kLaneRule));
  EXPECT_THAT(Rules({.command = "python3 a_test.py | python3 b_test.py"}),
              ElementsAre(kDirectTest, kDirectTest));
}

TEST_F(BashGuardTest, OnlyToolsThatRunAShellAreJudged) {
  EXPECT_THAT(Rules({.command = "pkill -f bazel", .tool = "Edit"}), IsEmpty());
  EXPECT_THAT(Rules({.command = "pkill -f bazel", .tool = "Monitor"}),
              ElementsAre(kPkillSelf));
  for (
      std::string_view input :
      {R"({"tool_name": "Read", "tool_input": {"file_path": "/x"}})",
       R"({"tool_name": "Read"})",
       // Watches a socket, and runs no shell.
       R"({"tool_name": "Monitor", "tool_input": {"ws": {"url": "wss://x"}}})"}) {
    EXPECT_THAT(JudgeInput(input).refusals, IsEmpty()) << input;
  }
}

struct BadInputCase {
  std::string input;
  std::string_view says;
};

TEST_F(BashGuardTest, AnInputThatIsNotAsDocumentedIsRefused) {
  constexpr size_t kDeep = 100000;
  constexpr std::string_view kNoObject = "is no JSON object";
  constexpr std::string_view kNoTool = "no string `tool_name`";
  constexpr std::string_view kNoCommand = "no string `tool_input.command`";
  std::vector<BadInputCase> cases = {
      {.input = "", .says = kNoObject},
      {.input = "not json", .says = kNoObject},
      {.input = "[1]", .says = kNoObject},
      {.input = "null", .says = kNoObject},
      {.input = "\xff", .says = kNoObject},
      {.input = std::string(kDeep, '['), .says = kNoObject},
      {.input = R"({"tool_input": {"command": "ls"}})", .says = kNoTool},
      {.input = R"({"tool": "Bash", "tool_input": {"command": "ls"}})",
       .says = kNoTool},
      {.input = R"({"tool_name": null, "tool_input": {"command": "ls"}})",
       .says = kNoTool},
      {.input = R"({"tool_name": 3, "tool_input": {"command": "ls"}})",
       .says = kNoTool},
      {.input = R"({"tool_name": "Bash"})", .says = kNoCommand},
      {.input = R"({"tool_name": "Bash", "tool_input": {"ws": {"url": "x"}}})",
       .says = kNoCommand},
  };
  for (std::string_view tool : {"Bash", "Monitor"}) {
    for (std::string_view arguments :
         {"null", "{}", R"({"command": 3})", R"({"command": null})", R"("ls")",
          R"(["ls"])"}) {
      cases.push_back(
          {.input = absl::StrCat(R"({"tool_name": ")", tool,
                                 R"(", "tool_input": )", arguments, "}"),
           .says = kNoCommand});
    }
  }
  for (const BadInputCase &bad : cases) {
    SCOPED_TRACE(bad.input.substr(0, kShown));
    GuardVerdict verdict = JudgeInput(bad.input);
    ASSERT_EQ(verdict.refusals.size(), 1);
    EXPECT_THAT(verdict.refusals[0].text(), HasSubstr(bad.says));
  }
}

// No input ends the guard, which would leave Claude Code to decide.
TEST_F(BashGuardTest, OddCommandsAreJudged) {
  constexpr size_t kLong = 200000;
  constexpr int kDepth = 200;
  std::string evals;
  for (int depth = 0; depth < kDepth; ++depth) absl::StrAppend(&evals, "eval ");
  for (const std::string &command : std::vector<std::string>{
           "'",
           "\"",
           "echo $(",
           "`",
           "ls \\",
           absl::StrCat("ls ", std::string_view("\0", 1), " -l"),
           "&& || ; |",
           "ls | | cat",
           "cat <<EOF\nx",
           "(ls",
           ")",
           "ls )",
           ">",
           "<(",
           "<(<(ls",
           "FOO=",
           "env",
           "bash -c",
           "eval",
           "python3 -",
           "python3 -m",
           "python3 --",
           "sed",
           "kill",
           "pkill -",
           "git",
           "git -C",
           "bazel",
           "bazel --",
           "cd",
           "xargs",
           "find -exec",
           "flock",
           "function",
           "\n\n\n",
           "ls \u202e\u00e9\u202c\U0001f600",
           std::string(kLong, 'a'),
           absl::StrCat(evals, "ls")}) {
    EXPECT_THAT(Rules({.command = command}, {.is_dirty = true}),
                testing::Not(Contains(kSed)))
        << command.substr(0, kShown);
  }
  EXPECT_THAT(Rules({.command = absl::StrCat(evals, "sed -i x y")}),
              ElementsAre(kSed));
}

TEST_F(BashGuardTest, OddFieldsAreJudged) {
  for (std::string_view value : {"null", "3", "[]", "{}", "\"\"", "\"x\""}) {
    for (std::string_view field : {"cwd", "agent_id"}) {
      EXPECT_THAT(
          RulesOf(JudgeInput(absl::StrCat(
              R"({"tool_name": "Bash", "tool_input": {"command": "sed -i"}, ")",
              field, "\": ", value, "}"))),
          ElementsAre(kSed));
    }
  }
}

struct LaneCase {
  std::string_view command = "bazel test //x";
  std::string_view directory;
  std::string_view project = kLane;
  std::string_view agent = {};
  bool is_refused = false;
};

TEST_F(BashGuardTest, OnlyTheAgentOfTheMainCheckoutRunsBazelThere) {
  std::string in_lane = absl::StrCat("cd ", kLane, " && bazel test //x");
  for (const LaneCase &lane : std::vector<LaneCase>{
           {.directory = "/home/test/dircachefs/lanes/lane-3"},
           {.directory = "/home/test/dircachefs/lanes/lane-8/dcfs"},
           {.directory = "/home/test/dircachefs/dcfs", .is_refused = true},
           {.directory = "/home/test/dircachefs/lanes", .is_refused = true},
           {.command = "bazel query //...",
            .directory = kMain,
            .project = kMain,
            .agent = "a1",
            .is_refused = true},
           {.directory = kMain, .project = kMain},
           {.command = in_lane,
            .directory = kMain,
            .project = kMain,
            .agent = "a1"},
           {.command = "cd $HOME/dircachefs; bazel test //x",
            .directory = "/",
            .is_refused = true},
           {.command = "cd -- ../../dcfs; bazel test //x",
            .directory = kLane,
            .is_refused = true},
           {.command = "cd $HOMES && bazel test //x", .directory = kMain},
           {.command = "cd - && cd /home/test/dircachefs; bazel test //x",
            .directory = kLane,
            .is_refused = true},
           {.command = "cd /home/test/./x/../dircachefs; bazel test //x",
            .directory = "/",
            .is_refused = true},
           {.command = "cd - && bazel test //x", .directory = kMain},
           {.command = "cd x && bazel test //x", .directory = ""},
           {.directory = kMain, .project = ""}}) {
    EXPECT_EQ(!Rules({.command = lane.command,
                      .directory = lane.directory,
                      .agent = lane.agent},
                     {.project = lane.project})
                   .empty(),
              lane.is_refused)
        << lane.command << " in " << lane.directory;
  }
}

TEST(NormalPathTest, TakesOutWhatAPathDoesNotNeed) {
  EXPECT_EQ(NormalPath("/a/./b//c/../d/"), "/a/b/d");
  EXPECT_EQ(NormalPath("/../a"), "/a");
  EXPECT_EQ(NormalPath("a/../../../b"), "../../b");
  EXPECT_EQ(NormalPath("a/.."), ".");
  EXPECT_EQ(NormalPath("/"), "/");
}

TEST_F(BashGuardTest, AResetAsksAboutTheTreeItChanges) {
  Session dirty = {.is_dirty = true};
  EXPECT_THAT(Rules({.command = "git reset --hard"}, dirty),
              ElementsAre(kResetHard));
  EXPECT_THAT(Rules({.command = "cd /a && git -C b reset --hard"}, dirty),
              ElementsAre(kResetHard));
  EXPECT_THAT(
      Rules({.command = "cd \"$X\" && git -C /abs reset --hard"}, dirty),
      ElementsAre(kResetHard));
  EXPECT_THAT(asked_, ElementsAre(kLane, "/a/b", "/abs"));
  asked_.clear();
  EXPECT_THAT(Rules({.command = "cd \"$X\" && git -C sub reset --hard"}, dirty),
              IsEmpty());
  EXPECT_THAT(Rules({.command = "git status && ls"}, dirty), IsEmpty());
  EXPECT_THAT(asked_, IsEmpty());
}

// What a search for processes says that is no match of its own command line.
TEST_F(BashGuardTest, ASearchThatCannotFindItselfIsAllowed) {
  for (std::string_view command :
       {"pgrep -x -f bazel", "pgrep -f", "pgrep -f -u", "pgrep bazel",
        "pgrep -f '^bazel' x"}) {
    EXPECT_THAT(Rules({.command = command}), IsEmpty()) << command;
  }
  EXPECT_THAT(Rules({.command = "pgrep -f -- bazel -x"}),
              ElementsAre(kPkillSelf));
}

TEST_F(BashGuardTest, AnAllowedKillRemindsOfTheRule) {
  for (std::string_view command :
       {"sudo kill -TERM 123", "pkill -x nothing", "kill 123 && kill 456"}) {
    GuardVerdict verdict = Judge({.command = command});
    EXPECT_THAT(verdict.refusals, IsEmpty());
    EXPECT_EQ(verdict.context,
              "Stop a process only by its exact, checked PID (AGENTS.md, "
              "\"Kill only your own processes\").")
        << command;
  }
  for (std::string_view command :
       {"echo 'kill", "echo kill --session x", "echo hi"}) {
    EXPECT_THAT(Judge({.command = command}).context, IsEmpty()) << command;
  }
  EXPECT_THAT(Judge({.command = "kill 1", .tool = "Edit"}).context, IsEmpty());
}

}  // namespace
}  // namespace dcfs
