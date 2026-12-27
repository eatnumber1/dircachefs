# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for bash_guard.py (plan steps 25.67 and 25.45 item 6).

Every refused command below is a known-bad fixture: the tool must refuse it,
and refuse it for the rule named beside it. The allowed commands are the
nearest commands that obey the rule. The self-check at the end fails when a
rule has no refused fixture, so a gate that refuses nothing cannot pass.
"""

import io
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

# Isolated host runs exclude adjacent modules, as in bash_guard.py.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bash_guard  # noqa: E402

MAIN = "/home/test/dircachefs"
LANE = MAIN + "/lanes/lane-8"
HOME = "/home/test"

PKILL = "rule-no-pkill-self"
MAIN_CHECKOUT = "rule-cd-into-lane"
RUN_FAST = "rule-no-bazel-run-fast"
RESET_HARD = "rule-no-reset-hard-dirty"
PIPE_BAZEL = "rule-no-pipe-bazel"
ADMISSION = "rule-parallelism-and-budget"
DIRECT_TEST = "rule-no-direct-test-run"
KILL_OTHERS = "rule-kill-only-your-own"
SED_IN_PLACE = "rule-no-sed-in-place"
NO_VERIFY = "rule-no-commit-no-verify"
NAME_STASH = "rule-name-the-stash"
ALL_RULES = [PKILL, MAIN_CHECKOUT, RUN_FAST, RESET_HARD, PIPE_BAZEL, ADMISSION,
             DIRECT_TEST, KILL_OTHERS, SED_IN_PLACE, NO_VERIFY,
             NAME_STASH]
GATE = "python3 -I tools/agents/bazel_gate.py "

REAL = {}


def write_proc(root, pid, comm, cwd, ppid=4200, sid=None, cmdline=None,
               environ=None):
    """Writes the files of /proc/PID that bash_guard reads, under root;
    `environ` (a dict) is its /proc/PID/environ."""
    directory = os.path.join(root, str(pid))
    os.makedirs(directory, exist_ok=True)
    with open(os.path.join(directory, "stat"), "w", encoding="utf-8") as f:
        f.write("%d (%s) S %d %d %d 0 -1 0\n" % (
            pid, comm, ppid, pid, pid if sid is None else sid))
    with open(os.path.join(directory, "comm"), "w", encoding="utf-8") as f:
        f.write(comm + "\n")
    with open(os.path.join(directory, "cmdline"), "wb") as f:
        f.write((cmdline or comm).replace(" ", "\0").encode() + b"\0")
    if cwd is not None:
        link = os.path.join(directory, "cwd")
        if os.path.islink(link):
            os.unlink(link)
        os.symlink(cwd, link)
    if environ is not None:
        with open(os.path.join(directory, "environ"), "wb") as f:
            f.write(b"".join(b"%s=%s\0" % (k.encode(), v.encode())
                             for k, v in environ.items()))


# The caller: Claude Code is process 50 (its own session), the hook 60.
CALLER_CLI = 50
CALLER_HOOK = 60
# Someone else's process: lane-9's test run, a session of its own, run by
# lane-9's Claude Code (4200), which is alive.
FOREIGN = 4242
FOREIGN_CLI = 4200


def make_proc_table(root):
    write_proc(root, CALLER_CLI, "claude", LANE, ppid=1, sid=CALLER_CLI)
    write_proc(root, CALLER_HOOK, "python3", LANE, ppid=CALLER_CLI,
               sid=CALLER_CLI)
    write_proc(root, FOREIGN_CLI, "claude", MAIN + "/lanes/lane-9", ppid=1,
               sid=FOREIGN_CLI)
    write_proc(root, FOREIGN, "sleep", MAIN + "/lanes/lane-9", ppid=FOREIGN_CLI,
               sid=FOREIGN, cmdline="sleep 600")
    return bash_guard.Procs(root, CALLER_HOOK)


PROC_DIRS = []


def setUpModule():
    PROC_DIRS.append(tempfile.mkdtemp(prefix="bash_guard_proc_"))
    REAL["procs"] = make_proc_table(PROC_DIRS[0])


def tearDownModule():
    shutil.rmtree(PROC_DIRS[0], ignore_errors=True)


# (command, rule it breaks)
REFUSED = [
    ("bazel test //tools/...", ADMISSION),
    ("pkill -f bazel", PKILL),
    ("pgrep -fa 'bazel test'", PKILL),
    ("pkill -9 -f dcfs_test", PKILL),
    ("cd lane && pkill --full foo", PKILL),
    ('pkill -f "bazel.*server"', PKILL),
    ("pgrep -f -u russ bazel", PKILL),
    ("bazel test //dcfs:foo_test", MAIN_CHECKOUT),
    ("cd " + MAIN + " && bazel build //...", MAIN_CHECKOUT),
    ("cd ~/dircachefs && bazel shutdown", MAIN_CHECKOUT),
    ("bazel --output_base=/x test //dcfs:foo_test", MAIN_CHECKOUT),
    ("bazel run --config=fast //tools:format", RUN_FAST),
    ("bazel run //tools:format --config fast", RUN_FAST),
    ("bazel --output_base=/x run --config=fast //tools:x", RUN_FAST),
    ("bazel run --config=agent --config=fast //tools:x", RUN_FAST),
    ("git reset --hard", RESET_HARD),
    ("git reset --hard origin/main", RESET_HARD),
    ("git -C /x reset --hard HEAD~1", RESET_HARD),
    ("git reset -q --hard HEAD", RESET_HARD),
    ("git add -A && git reset --hard", RESET_HARD),
    ("git clean -fd && git reset --hard", RESET_HARD),
    ("git merge topic && git reset --hard", RESET_HARD),
    ("bazel test //x | tail -1 && git commit -m x", PIPE_BAZEL),
    ("bazel build //x 2>&1 | tail -20 && ls", PIPE_BAZEL),
    ("bazel test //... | grep FAIL && echo hi", PIPE_BAZEL),
    ("bazel build //x | head -5 && ls", PIPE_BAZEL),
    ("bazel test //x | tail -1 && ls || echo failed", PIPE_BAZEL),
    ("cd x && bazel test //x | tail -1 && git commit -m x", PIPE_BAZEL),
    ("bazel test //x | tail -1 &&\n git commit -m x", PIPE_BAZEL),
    ("set +o pipefail; bazel test //x | tail -1 && ls", PIPE_BAZEL),
    ("set -o pipefail; set +o pipefail; bazel test //x | tail && ls",
     PIPE_BAZEL),
    ("bazel test //x | tail -1 || echo failed && ls", PIPE_BAZEL),
    ("grep -v '|' log; bazel test //x | tail -1 && ls", PIPE_BAZEL),
    ("bazel build //x | grep '&&' && ls", PIPE_BAZEL),
    ("bazel test //x | tail -1 && \\\n git commit -m x", PIPE_BAZEL),
    ("FOO=1 bazel test //x |& tail -3 && ls", PIPE_BAZEL),
    ("bazelisk test //x | tail -1 && ls", PIPE_BAZEL),
    # A test run outside Bazel (F796: api_credit_test wrote the real ledger).
    ("python3 tools/agents/api_credit_test.py", DIRECT_TEST),
    ("python3 -I tools/agents/api_credit_test.py", DIRECT_TEST),
    ("python tools/x_test.py --verbose", DIRECT_TEST),
    ("cd tools/agents && python3 api_credit_test.py", DIRECT_TEST),
    ("FOO=1 python3 -u tools/x_test.py", DIRECT_TEST),
    ('bash -c "python3 tools/x_test.py"', DIRECT_TEST),
    ('eval "python3 tools/x_test.py"', DIRECT_TEST),
    ("python3 -W ignore tools/x_test.py", DIRECT_TEST),
    ("python3 tools/x_test.py | tail -3", DIRECT_TEST),
    ("python3 -m unittest tools.agents.api_credit_test", DIRECT_TEST),
    ("python3 -m pytest tools/x_test.py", DIRECT_TEST),
    ("pytest tools/agents/x_test.py", DIRECT_TEST),
    ("./bazel-bin/tools/format_test", DIRECT_TEST),
    ("bazel-bin/dcfs/foo_test --gtest_filter=A.B", DIRECT_TEST),
    ("/home/test/dircachefs/bazel-bin/dcfs/foo_test", DIRECT_TEST),
    ("bash test/qemu/foo_test.sh", DIRECT_TEST),
    ("sh tools/x_test.sh", DIRECT_TEST),
    ("./tools/x_test.py", DIRECT_TEST),
    ("time python3 tools/x_test.py", DIRECT_TEST),
    ("nohup python3 tools/x_test.py &", DIRECT_TEST),
    ("true && env FOO=1 python3 tools/x_test.py", DIRECT_TEST),
    # A process that belongs to another lane.
    ("kill %d" % FOREIGN, KILL_OTHERS),
    ("pkill sleep", KILL_OTHERS),
    # An edit in place, in each way GNU sed takes the option.
    ("sed -i s/a/b/ x.cc", SED_IN_PLACE),
    ("sed -i.bak s/a/b/ x.cc", SED_IN_PLACE),
    ("sed -i_x s/a/b/ x.cc", SED_IN_PLACE),
    ("sed --in-place s/a/b/ x.cc", SED_IN_PLACE),
    ("sed --in-place=.bak s/a/b/ x.cc", SED_IN_PLACE),
    ("sed --in-pl s/a/b/ x.cc", SED_IN_PLACE),
    ("sed -Ei s/a/b/ x.cc", SED_IN_PLACE),
    ("sed s/a/b/ x.cc -i", SED_IN_PLACE),
    ("sed -e s/a/b/ -i x.cc", SED_IN_PLACE),
    ("/usr/bin/sed -i s/a/b/ x.cc", SED_IN_PLACE),
    ("git status && sed -i '' /dev/null", SED_IN_PLACE),
    ("git status; sed -i.bak '' /dev/null || true", SED_IN_PLACE),
    ("for f in a b; do sed -i s/a/b/ $f; done", SED_IN_PLACE),
    ("LC_ALL=C timeout 5 sed -i s/a/b/ x.cc", SED_IN_PLACE),
    ("grep -l a *.cc | xargs -n 1 sed -i s/a/b/", SED_IN_PLACE),
    ("find . -name '*.cc' -exec sed -i s/a/b/ {} +", SED_IN_PLACE),
    ("find . -exec grep -q a {} \\; -exec sed -i s/a/b/ {} \\;",
     SED_IN_PLACE),
    ("bash -c 'sed -i s/a/b/ x.cc'", SED_IN_PLACE),
    # Behind a here-document, whose body is no command.
    ("python3 -I - <<'EOF'\nprint(\"it's\")\nEOF\nsed -i s/a/b/ x.cc",
     SED_IN_PLACE),
    ("cat <<EOF\nx\nEOF\nsed -i.x 2>/dev/null </dev/null; :", SED_IN_PLACE),
    ("cat <<-\"E F\" >out\n\tit's\n\tE F\nsed -i s/a/b/ x.cc", SED_IN_PLACE),
    ("cat <<A - << \\B\n(\nA\n)\nB\nsed -i s/a/b/ x.cc", SED_IN_PLACE),
    ("cat <<EOF; sed -i s/a/b/ x.cc\nx\nEOF", SED_IN_PLACE),
    # A commit without its hook, in each way git takes the option.
    ("git commit --no-verify -m x", NO_VERIFY),
    ("git commit -m x --no-verify", NO_VERIFY),
    ("git commit --no-veri -m x", NO_VERIFY),
    ("git commit -n -m x", NO_VERIFY),
    ("git commit -anm x", NO_VERIFY),
    ("git commit --amend -qn", NO_VERIFY),
    ("git commit -S -n -m x", NO_VERIFY),
    ("git commit -uno -n -m x", NO_VERIFY),
    ("git commit --message x -n", NO_VERIFY),
    ("git commit --message=x -n", NO_VERIFY),
    ("git -C /abs -c user.name=x commit -n -F msg", NO_VERIFY),
    ("git merge --no-verify topic", NO_VERIFY),
    ("git add x && GIT_EDITOR=true timeout 5 git commit -n", NO_VERIFY),
    ("bash -c 'git commit -n -m x'", NO_VERIFY),
    ("git commit -m '' -n", NO_VERIFY),
    ("echo x | xargs git commit -n -m", NO_VERIFY),
    ("git commit -F - --no-verify <<'EOF'\nit's\nEOF", NO_VERIFY),
    # The stash entry that happens to be the newest.
    ("git stash drop", NAME_STASH),
    ("git stash pop", NAME_STASH),
    ("git stash pop --index -q", NAME_STASH),
    ("git -C /abs stash drop --quiet", NAME_STASH),
    ("cd x && GIT_PAGER=cat timeout 5 git stash pop", NAME_STASH),
    ("bash -c 'git stash drop'", NAME_STASH),
    # A stash that failed, or that had nothing to save, leaves an older entry
    # under the number.
    ("git stash push x.cc; git stash drop stash@{0}", NAME_STASH),
    ("git stash\ngit stash pop stash@{0}", NAME_STASH),
    ("git stash -u && git stash pop 0", NAME_STASH),
    ("git stash save x && make && git stash drop 'stash@{0}'", NAME_STASH),
    ("bash -c 'git stash && git stash pop 0'", NAME_STASH),
    # Beside a comment, which ends with its line, and a `#` that begins none.
    ("ls # note\nsed -i s/a/b/ x.cc", SED_IN_PLACE),
    ("ls # it's\nsed -i s/a/b/ x.cc", SED_IN_PLACE),
    ("# it's <<EOF\ncat <<EOF\nit's\nEOF\nsed -i s/a/b/ x.cc", SED_IN_PLACE),
    ("ls;# note\nsed -i s/a/b/ x.cc", SED_IN_PLACE),
    ("echo a#b && sed -i s/a/b/ x.cc", SED_IN_PLACE),
    ("echo $# && sed -i s/a/b/ x.cc", SED_IN_PLACE),
    ("echo a\\\n#b && sed -i s/a/b/ x.cc", SED_IN_PLACE),
    ("echo a\\;#b && sed -i s/a/b/ x.cc", SED_IN_PLACE),
    # Beside a redirect that touches another operator.
    ("diff <(sed -i s/a/b/ x.cc) y", SED_IN_PLACE),
    ("ls | tee >(sed -i s/a/b/ x.cc)", SED_IN_PLACE),
    ("ls > >(sed -i s/a/b/ x.cc)", SED_IN_PLACE),
    ("cat < <(sed -i s/a/b/ x.cc)", SED_IN_PLACE),
    ("diff <(cat <(ls) (ls); sed -i s/a/b/ x.cc) y", SED_IN_PLACE),
    ("diff <(ls) <(ls); sed -i s/a/b/ x.cc", SED_IN_PLACE),
    # Which leaves the command around it whole.
    (GATE + "test //x <(ls) | tail -5 && git push", PIPE_BAZEL),
    (GATE + "test //x | tail -5 >(tee x) && git push", PIPE_BAZEL),
    (GATE + "test //x | grep -f <(ls | cat) && git push", PIPE_BAZEL),
    ("(" + GATE + "test //x | tail -5 <(ls)) &&\n git push", PIPE_BAZEL),
    ("diff <(" + GATE + "test //x | tail && ls) y", PIPE_BAZEL),
    ("ls\n>x sed -i s/a/b/ x.cc", SED_IN_PLACE),
    ("(ls)>x sed; (ls)&>x; sed -i s/a/b/ x.cc", SED_IN_PLACE),
    ("ls &&>x sed -i s/a/b/ x.cc", SED_IN_PLACE),
]

# (command, dirty), run in the lane: all allowed.
ALLOWED = [
    ("pgrep -f '^bazel\\(name\\)'", False),
    ("pkill -f 'ba[z]el'", False),
    ("pkill bazel", False),
    # The body of a here-document is text, also with an apostrophe in it.
    ("cat >x <<'EOF'\nsed -i it's s/a/b/ x.cc\nEOF\ngit status", False),
    ("cat <<EOF\nsed -i s/a/b/ x.cc\n EOF\nEOF", False),
    # What only looks like one, and one that does not end.
    ("cat <<<EOF\nls", False),
    ("echo '<<EOF'\nls", False),
    ("cat <<EOF\nsed -i s/a/b/ x.cc", False),
    ("echo $((1<<2))", False),
    ("pgrep -u russ bazel", False),
    ("pgrep -f '('", False),
    ("echo pkill -f bazel", False),
    ('pkill -f "bazel', False),
    ("kill 1234", False),
    (GATE + "test //dcfs:foo_test", False),
    ("cd " + LANE + " && " + GATE + "test //dcfs:foo_test", False),
    ("cd " + MAIN + "/lanes/lane-3 && " + GATE + "build //x", False),
    ("cd /tmp/wt && " + GATE + "build //x", False),
    ('cd "$SOMEWHERE" && ' + GATE + 'build //x', False),
    (GATE + "test --config=fast //tools/...", False),
    (GATE + "build --config=fast //...", False),
    (GATE + "run //tools:format", False),
    (GATE + "run //tools:test_first_tool -- --first=a --last=b "
     "--bazel_flag=--config=fast", False),
    ("git reset --hard", False),
    ("git reset --soft HEAD~1", True),
    ("git reset HEAD file", True),
    ("git stash && git reset --hard", True),
    ("git commit -am x && git reset --hard HEAD~1", True),
    ("git status", True),
    (GATE + "test //x | tail -1", False),
    ("cd " + LANE + " && " + GATE + "test //x | tail -1", False),
    ("echo a && bazel info | tail -1", False),
    ("set -o pipefail && " + GATE + "test //x | tail -1 && git commit -m x",
     False),
    ("set -eo pipefail; " + GATE + "test //x | tail -1 && ls", False),
    (GATE + "test //x && git commit -m x", False),
    (GATE + "test //x > /tmp/log 2>&1 && tail -5 /tmp/log", False),
    (GATE + "test //x | tee /tmp/log && ls", False),
    (GATE + "test //x | tail -1 || echo failed", False),
    (GATE + "test //x | tail -1; git commit -m x", False),
    (GATE + "test //x | tail -1; a && b", False),
    (GATE + "test //x | tail -1\nls && ls", False),
    (GATE + "test //x | tail -1 & ls && ls", False),
    ("set -euo pipefail; " + GATE + "test //x | tail -1 && ls", False),
    (GATE + "test //x '|' tail -1 && ls", False),
    (GATE + 'test //x "|" grep -1 && ls', False),
    ("echo ';' && git reset --hard", False),
    (GATE + "test //x | tail -1\ngit commit -m x", False),
    ("cat log | grep bazel && ls", False),
    ("git log | head -3 && ls", False),
    ("cat <<EOF\nbazel test //x | tail -1 && ls\nEOF", False),
    ("", False),
    (GATE + "bazel test //x >| .review/x.log 2>&1", False),
    ("true && > .review/x", False),
    ("echo hi | cat", False),
    # Unparseable commands are allowed.
    ("python3 'tools/x_test.py", False),
    ("cat <<EOF\npython3 tools/x_test.py\nEOF", False),
    # A sh -c or eval script is checked as commands; a clean one is allowed.
    ('bash -c "cat docs/x.md"', False),
    ("eval ls docs", False),
    # A test file is read, edited and committed freely; only running it
    # outside Bazel is refused.
    ("cat tools/agents/api_credit_test.py", False),
    ("grep -n def tools/agents/api_credit_test.py", False),
    ("git add tools/x_test.py && git commit -m x", False),
    ("wc -l tools/x_test.py", False),
    ("ls bazel-bin/tools/format_test", False),
    ("echo python3 tools/x_test.py", False),
    ("python3 -I tools/agents/api_credit.py report", False),
    ("python3 -I tools/repo_shape.py", False),
    ("python3 tools/gen_test_data.py", False),
    ("python3 -c 'print(1)'", False),
    ("python3 -m json.tool x.json", False),
    ("python3 -I tools/agents/dashboard_lanes.py stop", False),
    (GATE + "test //tools/agents:api_credit_test", False),
    (GATE + "run //tools:test_first_tool -- --first=a", False),
    # sed that writes no file is the permission check's to judge, and a
    # word that only looks like the option is none.
    ("sed -n 1,5p x.cc", False),
    ("sed -e -i x.cc", False),
    ("sed -ne -i x.cc", False),
    ("sed -f -i x.cc", False),
    ("sed -fi x.cc", False),
    ("sed --expression -i x.cc", False),
    ("sed -n -- -i", False),
    ("grep -i sed x.cc", False),
    ("echo sed -i x.cc", False),
    ("git commit -m 'no sed -i here'", False),
    ("ls | xargs grep -i sed", False),
    ("find . -name sed -exec grep -i a {} +", False),
    ("find . -exec sed -n 1p {} \\; -iname x", False),
    ("cat <<EOF\nsed -i s/a/b/ x.cc\nEOF", False),
    # A comment is no command.
    ("ls # sed -i s/a/b/ x.cc", False),
    ("# sed -i s/a/b/ x.cc\nls", False),
    ("ls && # sed -i s/a/b/ x.cc\n  # sed -i s/a/b/ x.cc\nls", False),
    # A commit whose hook runs: the option's letters in a value, a path or
    # another option.
    ("git commit -m 'no --no-verify and no -n'", False),
    ("git commit -m --no-verify", False),
    ("git commit -m -n", False),
    ("git commit -am -n", False),
    ("git commit -mn", False),
    ("git commit --message -n", False),
    ("git commit --author -n -m x", False),
    ("git commit -uno -m x", False),
    ("git commit -Sn -m x", False),
    ("git commit -m x -- -n", False),
    ("git commit --no-edit --amend", False),
    ("git commit --no-verbose -m x", False),
    ("git commit --verify -m x", False),
    # -n is another option elsewhere: no diffstat, a count, a dry run.
    ("git merge -n topic", False),
    ("git log -n 3 -- commit", False),
    ("git clean -n", False),
    ("echo git commit --no-verify", False),
    # A stash entry that is named, and what drops none.
    ("git stash drop stash@{2}", False),
    ("git stash pop --index 'stash@{0}'", False),
    ("git stash drop -q 1", False),
    ("git stash pop \"stash@{$n}\"", False),
    ("git stash list; git stash drop stash@{1}", False),
    ("git stash drop stash@{1}; git stash push x.cc", False),
    ("git stash && git stash list", False),
    ("git stash push -m pop", False),
    ("git stash apply", False),
    ("git log -- stash pop", False),
    ("echo git stash drop", False),
]


def hook(command, cwd=LANE, tool="Bash", agent_id=None):
    data = {"hook_event_name": "PreToolUse", "tool_name": tool, "cwd": cwd,
            "tool_input": {"command": command}}
    if agent_id:
        data["agent_id"] = agent_id
    return data


def decide(command, cwd=LANE, project=LANE, agent_id=None, dirty=False,
           tool="Bash", dirty_paths=None, procs=None):

    def tree_is_dirty(path):
        if dirty_paths is not None:
            dirty_paths.append(path)
        return dirty

    return bash_guard.decide(hook(command, cwd, tool, agent_id), project, HOME,
                             tree_is_dirty, procs or REAL["procs"])


def rules(refusals):
    return sorted(r.rule for r in refusals)


class RefusedTest(unittest.TestCase):

    def test_each_known_bad_command_is_refused_for_its_rule(self):
        for command, rule in REFUSED:
            with self.subTest(command=command):
                # Only the main-checkout case runs from the main checkout;
                # every other case runs from the lane, as a lane agent does.
                cwd = MAIN if rule == MAIN_CHECKOUT else LANE
                self.assertIn(rule, rules(decide(command, cwd=cwd,
                                                 dirty=True)))

    def test_message_cites_the_anchor_and_gives_a_fix(self):
        for command, rule in REFUSED:
            with self.subTest(command=command):
                cwd = MAIN if rule == MAIN_CHECKOUT else LANE
                found = [r for r in decide(command, cwd=cwd, dirty=True)
                         if r.rule == rule]
                self.assertTrue(found)
                self.assertIn(bash_guard.RULE_FILE[rule],
                              found[0].message)
                self.assertIn("Fix:", found[0].message)

    def test_a_command_breaking_two_rules_is_refused_for_both(self):
        got = rules(decide("cd " + MAIN + " && bazel run --config=fast //x"))
        self.assertEqual(got, sorted([MAIN_CHECKOUT, RUN_FAST, ADMISSION]))


class AdmissionTest(unittest.TestCase):

    def test_bare_heavy_bazel_requires_the_gate(self):
        # An empty environment: nothing in it can excuse the bare command.
        with mock.patch.dict(os.environ, {}, clear=True):
            self.assertEqual(
                rules(decide("bazel test //tools/...")), [ADMISSION])
            self.assertEqual(decide(GATE + "bazel test //tools/..."), [])

    def test_a_remote_build_needs_the_gate(self):
        # The gate decides 0 or 1 units for --config=remote (bazel_gate.py).
        for command in ("bazel build --config=remote //dcfs/...",
                        "bazel test --config=remote --jobs=64 //dcfs/...",
                        "bazel test --config remote //dcfs/...",
                        "bazel --config=remote test //dcfs/...",
                        "bazel test --config=remote --config=fast //tools/..."):
            self.assertEqual(rules(decide(command)), [ADMISSION], command)
            self.assertEqual(decide(GATE + command), [], command)

    def test_a_remote_query_and_the_gated_remote_run_pass(self):
        self.assertEqual(decide("bazel query --config=remote //..."), [])
        self.assertEqual(decide(
            GATE + "bazel test --config=remote --config=fast //tools/..."),
                         [])


class AllowedTest(unittest.TestCase):

    def test_each_obedient_command_is_allowed(self):
        for command, dirty in ALLOWED:
            with self.subTest(command=command, dirty=dirty):
                self.assertEqual(decide(command, dirty=dirty), [])

    def test_a_tool_other_than_bash_is_allowed(self):
        self.assertEqual(decide("pkill -f bazel", tool="Edit"), [])

    def test_monitor_runs_a_command_so_it_is_judged_like_bash(self):
        # Monitor runs a shell command in the background (the tools
        # reference, "Monitor"), so the same rules apply to its command.
        for command in ("pkill -f bazel", "bazel test //..."):
            with self.subTest(command=command):
                self.assertEqual(rules(decide(command, tool="Monitor")),
                                 rules(decide(command)))
                self.assertNotEqual(decide(command, tool="Monitor"), [])
        reminder = bash_guard.kill_reminder(hook("kill 1", tool="Monitor"))
        self.assertNotEqual(reminder, "")
        self.assertEqual(reminder, bash_guard.kill_reminder(hook("kill 1")))

    def test_a_command_tool_without_a_command_is_refused(self):
        # The harness changed its PreToolUse contract if a Bash call has
        # no command string (Opus r1 on F813): every guard would be off.
        for tool in bash_guard.COMMAND_TOOLS:
            for tool_input in (None, {}, {"command": 3}, {"command": None},
                               "ls", ["ls"]):
                with self.subTest(tool=tool, tool_input=tool_input):
                    refusals = bash_guard.decide(
                        {"tool_name": tool, "tool_input": tool_input}, LANE,
                        HOME, lambda path: True)
                    self.assertEqual(len(refusals), 1)
                    self.assertIn("PreToolUse contract changed",
                                  refusals[0].message)
            with self.subTest(tool=tool, tool_input="absent"):
                self.assertEqual(len(bash_guard.decide(
                    {"tool_name": tool}, LANE, HOME, lambda path: True)), 1)

    def test_the_refusal_of_a_missing_command_names_that_cause(self):
        # The input was readable, so "unreadable" would send the reader
        # to the wrong place (Opus r2 on F813).
        (refusal,) = bash_guard.decide(
            {"tool_name": "Bash", "tool_input": {}}, LANE, HOME,
            lambda path: True)
        self.assertIn("has no command string", refusal.message)
        self.assertNotIn("unreadable", refusal.message)

    def test_a_monitor_websocket_watch_has_no_command_and_is_allowed(self):
        # A WebSocket watch takes `ws` in place of `command` (the tools
        # reference, "Monitor", as Opus r2 read it): no shell runs.
        self.assertEqual(bash_guard.decide(
            {"tool_name": "Monitor",
             "tool_input": {"ws": {"url": "wss://example.test/x"}}},
            LANE, HOME, lambda path: True), [])

    def test_a_ws_alongside_a_missing_command_on_bash_is_still_refused(self):
        self.assertEqual(len(bash_guard.decide(
            {"tool_name": "Bash",
             "tool_input": {"ws": {"url": "wss://example.test/x"}}},
            LANE, HOME, lambda path: True)), 1)

    def test_a_missing_or_non_string_tool_name_is_refused(self):
        # The hook is registered only for Bash|Monitor, so a call with no
        # tool_name means the harness renamed the key (Opus r2 on F813).
        for hook_input in ({"tool_input": {"command": "pkill -f x"}},
                           {"tool_name": None,
                            "tool_input": {"command": "pkill -f x"}},
                           {"tool_name": 3,
                            "tool_input": {"command": "pkill -f x"}}):
            with self.subTest(hook=hook_input):
                refusals = bash_guard.decide(hook_input, LANE, HOME,
                                             lambda path: True)
                self.assertEqual(len(refusals), 1)
                self.assertIn("tool_name", refusals[0].message)

    def test_a_tool_that_is_not_a_command_tool_is_allowed_without_one(self):
        self.assertEqual(bash_guard.decide(
            {"tool_name": "Read", "tool_input": {"file_path": "/x"}}, LANE,
            HOME, lambda path: True), [])
        self.assertEqual(bash_guard.decide({"tool_name": "Read"}, LANE, HOME,
                                           lambda path: True), [])


class KillOwnerTest(unittest.TestCase):
    """rule-kill-only-your-own (Main, F838): a kill, pkill or killall of a
    process that is not the caller's is refused, naming its owner's lane."""

    def setUp(self):
        self.root = tempfile.mkdtemp(prefix="bash_guard_kill_")
        self.addCleanup(shutil.rmtree, self.root, ignore_errors=True)
        self.procs = make_proc_table(self.root)

    def refused(self, command, project=LANE):
        refusals = decide(command, project=project, procs=self.procs)
        self.assertTrue(refusals, "not refused: " + command)
        self.assertEqual([r.rule for r in refusals], [KILL_OTHERS] * len(
            refusals), command)
        return refusals

    def allowed(self, command, project=LANE):
        self.assertEqual(decide(command, project=project, procs=self.procs),
                         [], command)

    def test_a_process_of_another_lane_is_refused_naming_its_owner(self):
        (refusal,) = self.refused("kill %d" % FOREIGN)
        self.assertIn(str(FOREIGN), refusal.message)
        self.assertIn("lane-9", refusal.message)
        self.assertIn("sleep", refusal.message)

    def test_every_way_to_name_the_signal_is_refused_for_a_foreign_pid(self):
        for command in ("kill -9 %d", "kill -KILL %d", "kill -SIGTERM %d",
                        "kill -s TERM %d", "kill -n 9 %d", "kill --signal "
                        "TERM %d", "kill -TERM 1 %d", "sudo kill %d",
                        "true && kill %d", "echo x | kill %d"):
            with self.subTest(command=command):
                self.refused(command % FOREIGN)

    def test_a_process_in_the_callers_lane_is_allowed(self):
        write_proc(self.root, 300, "sleep", LANE + "/dcfs", sid=300)
        write_proc(self.root, 301, "sleep", LANE + ".gate", sid=301)
        self.allowed("kill 300")
        self.allowed("kill -9 301")

    def test_a_lane_whose_name_starts_like_the_callers_is_not_its_own(self):
        write_proc(self.root, 302, "sleep", LANE + "0/dcfs", sid=302)
        (refusal,) = self.refused("kill 302")
        self.assertIn("lane-80", refusal.message)

    def test_a_process_in_the_callers_session_is_allowed(self):
        write_proc(self.root, 310, "sleep", "/tmp", ppid=1, sid=CALLER_CLI)
        self.allowed("kill 310")

    def test_a_descendant_of_the_callers_session_is_allowed(self):
        write_proc(self.root, 320, "setsid", "/tmp", ppid=CALLER_CLI, sid=320)
        write_proc(self.root, 321, "sleep", "/tmp", ppid=320, sid=320)
        self.allowed("kill 321")

    def test_a_process_reparented_out_of_the_session_is_not_the_callers(self):
        write_proc(self.root, 330, "sleep", "/tmp", ppid=1, sid=330)
        (refusal,) = self.refused("kill 330")
        self.assertIn("/tmp", refusal.message)

    def test_the_main_checkout_does_not_own_the_lanes_below_it(self):
        self.refused("kill %d" % FOREIGN, project=MAIN)
        write_proc(self.root, 340, "sleep", MAIN + "/docs", sid=340)
        self.allowed("kill 340", project=MAIN)

    # F1108: a session's runs belong to it in every lane. A session's CLI
    # sets CLAUDE_CODE_SESSION_ID, which everything it starts inherits (Brooks,
    # 2026-11-19), so the hook's own environment and the target's
    # /proc/PID/environ name the same launcher.
    SESSION = "968b38c9-f102-4f46-9875-6beafd8dff8e"
    OTHER_SESSION = "11111111-2222-3333-4444-555555555555"

    def as_session(self, session=SESSION):
        """The caller's hook runs in the session `session`."""
        write_proc(self.root, CALLER_HOOK, "python3", LANE, ppid=CALLER_CLI,
                   sid=CALLER_CLI,
                   environ={"CLAUDE_CODE_SESSION_ID": session})

    def test_a_run_the_session_launched_into_another_lane_is_allowed(self):
        self.as_session()
        lane63 = MAIN + "/lanes/lane-63"
        write_proc(self.root, 400, "python3", lane63, ppid=FOREIGN_CLI,
                   sid=400, cmdline="python3 -I tools/agents/land.py x",
                   environ={"CLAUDE_CODE_SESSION_ID": self.SESSION})
        # The run's children inherit the launcher: its worker CLI and what
        # that started, whatever agent sits between.
        write_proc(self.root, 401, "claude", lane63, ppid=400, sid=401,
                   environ={"CLAUDE_CODE_SESSION_ID": self.SESSION})
        write_proc(self.root, 402, "bazel", lane63, ppid=401, sid=402,
                   environ={"CLAUDE_CODE_SESSION_ID": self.SESSION})
        for pid in (400, 401, 402):
            with self.subTest(pid=pid):
                self.allowed("kill %d" % pid)

    def test_a_detached_run_of_the_session_is_allowed(self):
        # Church, 2026-11-19: a land started with setsid is reparented to
        # init and sits in another lane.
        self.as_session()
        write_proc(self.root, 410, "python3", MAIN + "/lanes/lane-63",
                   ppid=1, sid=410, cmdline="python3 -I tools/agents/land.py",
                   environ={"CLAUDE_CODE_SESSION_ID": self.SESSION})
        self.allowed("kill 410")

    def test_another_sessions_run_is_refused_naming_its_lane(self):
        self.as_session()
        write_proc(self.root, 420, "python3", MAIN + "/lanes/lane-64",
                   ppid=FOREIGN_CLI, sid=420,
                   environ={"CLAUDE_CODE_SESSION_ID": self.OTHER_SESSION})
        (refusal,) = self.refused("kill 420")
        self.assertIn("lane-64", refusal.message)

    def test_a_process_with_no_recorded_launcher_is_not_the_sessions(self):
        self.as_session()
        write_proc(self.root, 430, "python3", MAIN + "/lanes/lane-64",
                   ppid=FOREIGN_CLI, sid=430, environ={"HOME": "/home/russ"})
        write_proc(self.root, 431, "python3", MAIN + "/lanes/lane-64",
                   ppid=FOREIGN_CLI, sid=431)  # no environ file: unreadable
        self.refused("kill 430")
        self.refused("kill 431")

    def test_the_launcher_settles_it_without_the_cwd_of_any_ancestor(self):
        # Dijkstra, 2026-11-19: the guard refused his own gate wedge, "cannot
        # tell whose process it is", for the unreadable cwd of an ancestor
        # (/proc/2219/cwd: Permission denied). The recorded launcher is the
        # answer, so no cwd is read.
        self.as_session()
        write_proc(self.root, 450, "python3", None, ppid=451, sid=450,
                   environ={"CLAUDE_CODE_SESSION_ID": self.SESSION})
        write_proc(self.root, 451, "bash", None, ppid=1, sid=451)
        self.allowed("kill 450")

    def test_a_caller_with_no_launcher_owns_no_run_by_it(self):
        write_proc(self.root, CALLER_HOOK, "python3", LANE, ppid=CALLER_CLI,
                   sid=CALLER_CLI, environ={"HOME": "/home/russ"})
        write_proc(self.root, 440, "python3", MAIN + "/lanes/lane-64",
                   ppid=FOREIGN_CLI, sid=440,
                   environ={"CLAUDE_CODE_SESSION_ID": self.SESSION})
        self.refused("kill 440")

    def test_only_a_session_id_is_a_launcher(self):
        # The caller and the target carry the same DCFS_DISPATCHER_STATE and
        # no session id: that variable names no launcher, so the kill of a
        # process in another lane is refused.
        state = {"DCFS_DISPATCHER_STATE": "/state/of/one/dispatcher",
                 "DCFS_DISPATCHER": "claude-code Dircachefs"}
        write_proc(self.root, CALLER_HOOK, "python3", LANE, ppid=CALLER_CLI,
                   sid=CALLER_CLI, environ=dict(state))
        write_proc(self.root, 462, "python3", MAIN + "/lanes/lane-64",
                   ppid=FOREIGN_CLI, sid=462, environ=dict(state))
        self.refused("kill 462")

    def test_a_pid_that_does_not_exist_is_allowed(self):
        self.allowed("kill 999999")

    def test_a_pid_whose_cwd_cannot_be_read_is_refused(self):
        # Fail closed (F798 ruling): no cwd, no proof it is the caller's.
        write_proc(self.root, 350, "sleep", None, sid=350)
        (refusal,) = self.refused("kill 350")
        self.assertIn("cannot", refusal.message)
        os.mkdir(os.path.join(self.root, "350", "cwd"))
        self.refused("kill 350")

    def test_a_pid_whose_stat_is_garbled_is_refused(self):
        write_proc(self.root, 351, "sleep", LANE, sid=351)
        with open(os.path.join(self.root, "351", "stat"), "w",
                  encoding="utf-8") as f:
            f.write("garbled\n")
        self.refused("kill 351")

    def test_a_deleted_cwd_is_still_attributed_to_its_lane(self):
        write_proc(self.root, 352, "sleep",
                   MAIN + "/lanes/lane-9/x (deleted)", sid=352)
        (refusal,) = self.refused("kill 352")
        self.assertIn("lane-9", refusal.message)

    def test_every_pid_is_checked(self):
        write_proc(self.root, 300, "sleep", LANE, sid=300)
        self.refused("kill 300 %d" % FOREIGN)
        self.refused("kill %d 300" % FOREIGN)

    def test_a_pid_that_cannot_be_resolved_is_refused(self):
        for command in ("kill $PID", "kill $(pgrep sleep)", "kill `pgrep x`",
                        "kill ${P}", "kill -- -%d" % FOREIGN, "kill 0",
                        "kill -- -1"):
            with self.subTest(command=command):
                (refusal,) = self.refused(command)
                self.assertIn("cannot", refusal.message)

    def test_kill_that_names_no_process_is_allowed(self):
        for command in ("kill -l", "kill -L", "kill -l 9", "kill %1",
                        "kill -0 %d" % FOREIGN, "kill --list"):
            with self.subTest(command=command):
                self.allowed(command)

    def test_text_that_mentions_kill_is_allowed(self):
        self.allowed("echo kill %d" % FOREIGN)
        self.allowed("git commit -m 'kill %d'" % FOREIGN)
        self.allowed("grep kill %d" % FOREIGN)

    def test_a_kill_inside_a_shell_script_is_checked(self):
        for command in ("bash -c 'kill %d'" % FOREIGN,
                        "sh -c \"echo hi && kill -9 %d\"" % FOREIGN,
                        "eval kill %d" % FOREIGN):
            with self.subTest(command=command):
                self.refused(command)

    def test_pkill_matches_the_command_name_like_pkill(self):
        write_proc(self.root, 360, "sleeper", LANE, sid=360)
        self.refused("pkill sleep")
        self.allowed("pkill -x sleeper")
        self.refused("pkill -x sleep")
        self.allowed("pkill nothing-by-this-name")

    def test_pkill_f_matches_the_whole_command_line(self):
        # Anchored: an unanchored pattern would match this very command.
        self.refused("pkill -f '^sleep 600'")
        self.allowed("pkill -f '^sleep 601'")
        self.refused("pkill -9 -f '^sleep 60'")
        self.refused("pkill -KILL -f '^sleep 60'")

    def test_pkill_of_only_the_callers_own_processes_is_allowed(self):
        write_proc(self.root, 370, "mytool", LANE, sid=370, cmdline="mytool 1")
        self.allowed("pkill mytool")
        write_proc(self.root, 371, "mytool", MAIN + "/lanes/lane-9", sid=371)
        (refusal,) = self.refused("pkill mytool")
        self.assertIn("371", refusal.message)
        self.assertNotIn("370", refusal.message)

    def test_pkill_with_a_selector_it_cannot_resolve_is_refused(self):
        for command in ("pkill -u russ sleep", "pkill -P 1 sleep",
                        "pkill -t pts/3", "pkill -s 4242", "pkill -g 4242",
                        "pkill -F pidfile", "pkill --parent 1 sleep"):
            with self.subTest(command=command):
                (refusal,) = self.refused(command)
                self.assertIn("cannot", refusal.message)

    def test_pkill_of_a_match_with_an_unreadable_cwd_is_refused(self):
        write_proc(self.root, 380, "mytool", None, sid=380)
        self.refused("pkill mytool")

    def test_pkill_skips_a_process_that_vanishes(self):
        write_proc(self.root, 381, "mytool", LANE, sid=381)
        os.unlink(os.path.join(self.root, "381", "comm"))
        self.allowed("pkill mytool")

    def test_killall_matches_the_command_name(self):
        self.refused("killall sleep")
        self.refused("killall -9 sleep")
        self.refused("killall -s TERM sleep")
        self.allowed("killall nothing-by-this-name")

    def test_a_negative_pid_after_the_signal_is_a_process_group(self):
        for command in ("kill -9 -1", "kill -KILL -%d" % FOREIGN,
                        "kill -s TERM -%d" % FOREIGN, "kill -n 9 -1",
                        "kill --signal TERM -1", "kill -TERM -1 -2"):
            with self.subTest(command=command):
                (refusal,) = self.refused(command)
                self.assertIn("cannot", refusal.message)

    def test_a_launcher_does_not_hide_the_kill(self):
        for command in ("timeout 5 kill %d", "timeout -s KILL 5 kill %d",
                        "nice kill %d", "nice -n 5 kill %d", "setsid kill %d",
                        "builtin kill %d", "busybox kill %d",
                        "stdbuf -o0 kill %d", "ionice -c3 kill %d",
                        "env FOO=1 timeout 5 kill %d",
                        "sudo -u root timeout 5 kill %d"):
            with self.subTest(command=command):
                self.refused(command % FOREIGN)

    def test_a_kill_fed_by_xargs_or_parallel_cannot_be_checked(self):
        for command in ("pgrep -f '^x' | xargs kill", "xargs kill -9",
                        "pgrep sleep | xargs -r kill", "ls | parallel kill",
                        "pgrep x | xargs pkill", "echo 1 | xargs -n1 killall"):
            with self.subTest(command=command):
                (refusal,) = self.refused(command)
                self.assertIn("cannot", refusal.message)

    def test_xargs_of_something_else_is_allowed(self):
        self.allowed("ls | xargs wc -l")
        self.allowed("pgrep sleep | xargs echo")

    def test_killall_checks_every_name(self):
        write_proc(self.root, 390, "mytool", LANE, sid=390)
        self.allowed("killall mytool")
        self.refused("killall mytool sleep")
        self.refused("killall sleep mytool")

    def test_killall_dash_I_ignores_case_and_dash_i_does_not(self):
        self.allowed("killall SLEEP")
        self.refused("killall -I SLEEP")
        self.allowed("killall -i SLEEP")

    def test_a_word_with_a_dash_after_the_first_pid_is_refused(self):
        # Opus r2 B1: bash ends option parsing at the first PID, so `-1`
        # after it is a process group and `-l` is no longer the list option.
        write_proc(self.root, 300, "sleep", LANE, sid=300)
        for command in ("kill 300 -1", "kill 300 -%d" % FOREIGN,
                        "kill %d -l" % FOREIGN, "kill %d -0" % FOREIGN,
                        "kill %d --list" % FOREIGN, "kill 300 -- 5",
                        "kill %1 -1"):
            with self.subTest(command=command):
                (refusal,) = self.refused(command)
                self.assertIn("cannot", refusal.message)

    def test_a_kill_after_a_reserved_word_is_checked(self):
        # Opus r2 B2: `do`, `then`, `else`, `elif`, `{`, `!` and the like
        # come before the command in the same simple command.
        for command in ("for p in 1; do kill %d; done", "while true; do kill "
                        "%d; done", "until false; do kill %d; done",
                        "if true; then kill %d; fi", "if true; then :; else "
                        "kill %d; fi", "if false; then :; elif kill %d; then "
                        ":; fi", "{ kill %d; }", "f() { kill %d; }; f",
                        "true || { kill %d; }", "if kill %d; then :; fi",
                        "! kill %d", "while kill %d; do :; done"):
            with self.subTest(command=command):
                self.refused(command % FOREIGN)

    def test_a_launcher_does_not_hide_a_shell_or_a_feeder(self):
        # Opus r2 B3: strip the launchers, then check what they run.
        for command in ("timeout 5 sh -c 'kill %d'",
                        "nice -n 5 sh -c \"kill %d\"",
                        "setsid bash -c 'kill %d'",
                        "busybox sh -c 'kill %d'", "env sh -c 'kill %d'",
                        "pgrep x | timeout 5 xargs kill",
                        "pgrep x | sudo -u root xargs kill",
                        "ls | nice -n 5 xargs -r kill",
                        "echo 1 | timeout 5 parallel kill",
                        "echo 1 | xargs sh -c 'kill $@' _",
                        "echo 1 | xargs -n1 sh -c 'kill $0'",
                        "flock /tmp/x -c 'kill %d'"):
            with self.subTest(command=command):
                self.refused(command % FOREIGN if "%d" in command else command)

    def test_a_launcher_of_something_else_is_allowed(self):
        for command in ("timeout 5 grep kill x", "sudo apt install killall",
                        "nice -n 5 echo kill 4242", "timeout 5 ls",
                        "ls | xargs -n1 echo", "timeout 5 sh -c 'echo kill'"):
            with self.subTest(command=command):
                self.allowed(command)

    def test_killall_matches_the_way_killall_does(self):
        # Opus r2 B4: -r is an extended-regex search; a name with a slash
        # matches by executable; a long name is cut to 15 characters.
        write_proc(self.root, 391, "abcdefghijklmno",
                   MAIN + "/lanes/lane-9", sid=391)
        self.refused("killall -r slee")
        self.refused("killall --regexp slee")
        self.allowed("killall -r '^nothing$'")
        (refusal,) = self.refused("killall /usr/bin/sleep")
        self.assertIn("cannot", refusal.message)
        self.refused("killall abcdefghijklmnopqrs")
        self.allowed("killall abcdefghijklmnX")

    def test_a_pattern_only_ere_understands_is_refused(self):
        # Opus r2 S5: \< \> and [[:class:]] mean other things in Python.
        for command in ("pkill '\\<sleep\\>'", "pkill 'sl[[:alpha:]]ep'",
                        "killall -r '[[:alpha:]]leep'", "pkill 'sl[[=e=]]ep'"):
            with self.subTest(command=command):
                (refusal,) = self.refused(command)
                self.assertIn("cannot", refusal.message)

    def test_a_later_signal_option_overrides_dash_zero(self):
        # Opus r3 1: bash parses -s and -n after -0, so the last wins.
        for command in ("kill -0 -s KILL %d", "kill -0 -n 9 %d",
                        "kill -0 --signal KILL %d", "kill -0 -s TERM %d"):
            with self.subTest(command=command):
                self.refused(command % FOREIGN)
        for command in ("kill -0 %d", "kill -s 0 %d", "kill -n 0 %d",
                        "kill -0 -- %d", "kill -0 $PID"):
            with self.subTest(command=command):
                self.allowed(command % FOREIGN if "%d" in command else command)

    def test_a_bracket_class_anywhere_in_a_pattern_is_refused(self):
        # Opus r3 2: `[:`, `[=` and `[.` in a bracket, first or not.
        for command in ("pkill 'slee[p[:digit:]]'", "killall -r 'slee[p[=p=]]'",
                        "pkill 'a[b[.c.]]'"):
            with self.subTest(command=command):
                (refusal,) = self.refused(command)
                self.assertIn("cannot", refusal.message)

    def test_a_kill_in_a_function_defined_with_the_keyword_is_checked(self):
        # Opus r3 3.
        for command in ("function f { kill %d; }; f",
                        "function f() { kill %d; }; f"):
            with self.subTest(command=command):
                self.refused(command % FOREIGN)

    def test_a_worker_started_under_the_same_shell_is_not_the_callers(self):
        # Main's ruling of 2026-11-10 (F838): the caller is the nearest
        # agent CLI above the hook. The top of the session is russ's tmux
        # pane, shared by Main and every worker started under it.
        lane9 = MAIN + "/lanes/lane-9"
        write_proc(self.root, 10, "tmux", "/", ppid=1, sid=10)
        write_proc(self.root, 11, "claude", LANE, ppid=10, sid=10)
        write_proc(self.root, 12, "python3", LANE, ppid=11, sid=10)
        write_proc(self.root, 20, "python3", lane9, ppid=10, sid=10)
        write_proc(self.root, 21, "claude", lane9, ppid=20, sid=21)
        write_proc(self.root, 22, "bazel", lane9, ppid=21, sid=22)
        write_proc(self.root, 13, "sleep", "/tmp", ppid=11, sid=13)
        self.procs = bash_guard.Procs(self.root, 12)
        (refusal,) = self.refused("kill 22")
        self.assertIn("lane-9", refusal.message)
        self.refused("kill 21")
        self.allowed("kill 13")

    def test_the_worker_the_caller_started_is_killable_not_its_subtree(
            self):
        # F851 (Opus r5 finding 6 on F838): a process's owner is the nearest
        # agent CLI above it. The caller may stop the worker agent CLI it
        # started (its owner is the caller) but not what runs inside the
        # worker (its owner is the worker), though all of it descends from
        # the caller.
        lane9 = MAIN + "/lanes/lane-9"
        write_proc(self.root, 80, "claude", lane9, ppid=CALLER_CLI, sid=80)
        write_proc(self.root, 81, "bazel", lane9, ppid=80, sid=81)
        write_proc(self.root, 82, "sleep", lane9, ppid=81, sid=81)
        self.allowed("kill 80")
        (refusal,) = self.refused("kill 81")
        self.assertIn("lane-9", refusal.message)
        self.refused("kill 82")

    def test_a_worker_started_through_a_script_is_killable_with_the_script(
            self):
        # Opus r1 on F851: a worker started by a script has the script
        # between the caller and the worker CLI. The script is no agent
        # CLI, so it is not the worker's owner: caller claude -> script ->
        # worker claude -> bazel.
        lane9 = MAIN + "/lanes/lane-9"
        write_proc(self.root, 90, "python3", lane9, ppid=CALLER_CLI, sid=90)
        write_proc(self.root, 91, "claude", lane9, ppid=90, sid=91)
        write_proc(self.root, 92, "bazel", lane9, ppid=91, sid=92)
        self.allowed("kill 90")
        self.allowed("kill 91")
        self.refused("kill 92")

    def test_a_process_with_no_agent_between_it_and_the_caller_is_allowed(
            self):
        lane9 = MAIN + "/lanes/lane-9"
        write_proc(self.root, 83, "setsid", lane9, ppid=CALLER_CLI, sid=83)
        write_proc(self.root, 84, "sleep", lane9, ppid=83, sid=83)
        self.allowed("kill 84")

    def test_the_caller_itself_is_its_own_even_under_another_agent(self):
        # The owner rule is for what runs below the caller: the caller's own
        # CLI is still the caller's when another agent started it.
        write_proc(self.root, 85, "claude", MAIN, ppid=1, sid=85)
        write_proc(self.root, 86, "claude", MAIN + "/lanes/lane-9", ppid=85,
                   sid=86)
        write_proc(self.root, 87, "python3", LANE, ppid=86, sid=86)
        self.procs = bash_guard.Procs(self.root, 87)
        self.allowed("kill 86")
        self.refused("kill 85")

    def test_the_real_agent_command_lines_are_agents(self):
        # Opus r4: measured on 2026-11-10 (ps -eo args): a native install
        # runs by its versioned path and the OpenCode server by its .exe.
        for text in (
                "claude", "claude -p --input-format stream-json --verbose",
                "/home/russ/.local/share/claude/versions/2.1.316 --resume "
                "/home/russ/.claude/projects/x/y.jsonl",
                "/home/russ/.local/bin/claude daemon run --json-path x",
                "/home/russ/.npm-packages/bin/opencode run --standalone",
                "/home/russ/.npm-packages/lib/node_modules/@opencode/cli/bin/"
                "opencode.exe serve --stdio --port 0",
                "node /x/claude-code/cli.js", "agy -p hi"):
            with self.subTest(text=text):
                self.assertTrue(bash_guard.AGENT_CLI.search(text))
        for text in ("grep claude notes", "vim claudes.txt",
                     "python3 claude_test.py", "less /x/claude/versions/y",
                     "bash -c echo"):
            with self.subTest(text=text):
                self.assertFalse(bash_guard.AGENT_CLI.search(text))

    def test_a_native_cli_under_the_same_shell_is_the_caller(self):
        # The same case as the tmux test, with the caller a native install.
        lane9 = MAIN + "/lanes/lane-9"
        native = "/home/russ/.local/share/claude/versions/2.1.316 --resume x"
        write_proc(self.root, 10, "tmux", "/", ppid=1, sid=10)
        write_proc(self.root, 11, "2.1.316", LANE, ppid=10, sid=10,
                   cmdline=native)
        write_proc(self.root, 12, "python3", LANE, ppid=11, sid=10)
        write_proc(self.root, 20, "2.1.316", lane9, ppid=10, sid=10,
                   cmdline=native)
        write_proc(self.root, 22, "bazel", lane9, ppid=20, sid=22)
        write_proc(self.root, 13, "sleep", "/tmp", ppid=11, sid=13)
        self.procs = bash_guard.Procs(self.root, 12)
        self.refused("kill 22")
        self.allowed("kill 13")

    def test_a_hook_run_by_hand_in_the_pane_shell_has_no_caller_to_anchor_on(
            self):
        # F852 (Carbon on slice 1): the hook's parent is the pane shell, the
        # leader of its session, shared by every process started under it:
        # nothing under it is the caller's, only the caller's own lane is.
        lane9 = MAIN + "/lanes/lane-9"
        write_proc(self.root, 70, "bash", "/tmp", ppid=1, sid=70)
        write_proc(self.root, 71, "python3", LANE, ppid=70, sid=70)
        write_proc(self.root, 72, "sleep", "/tmp", ppid=70, sid=72)
        write_proc(self.root, 73, "claude", lane9, ppid=70, sid=73)
        write_proc(self.root, 74, "python3", lane9, ppid=70, sid=74)
        write_proc(self.root, 75, "sleep", LANE, ppid=70, sid=75)
        self.procs = bash_guard.Procs(self.root, 71)
        (refusal,) = self.refused("kill 72")
        self.assertIn("/tmp", refusal.message)
        self.refused("kill 73")
        self.refused("kill 74")
        self.refused("kill 70")
        self.refused("kill %d" % FOREIGN)
        self.allowed("kill 75")
        self.assertEqual(self.procs.caller(), (None, None))
        self.assertTrue(any("no agent" in note for note in self.procs.notes))

    def test_a_hook_whose_parent_is_gone_has_no_caller_to_anchor_on(self):
        write_proc(self.root, 77, "python3", LANE, ppid=0, sid=77)
        write_proc(self.root, 78, "sleep", "/tmp", ppid=1, sid=78)
        self.procs = bash_guard.Procs(self.root, 77)
        self.refused("kill 78")
        self.assertEqual(self.procs.caller(), (None, None))

    def test_a_hook_whose_parent_has_no_proc_entry_has_no_caller_to_anchor_on(
            self):
        write_proc(self.root, 77, "python3", LANE, ppid=9999, sid=77)
        write_proc(self.root, 78, "sleep", "/tmp", ppid=1, sid=78)
        self.procs = bash_guard.Procs(self.root, 77)
        self.refused("kill 78")
        self.assertEqual(self.procs.caller(), (None, None))

    def test_with_no_agent_above_only_the_hooks_parent_tree_is_the_callers(
            self):
        # The session top is russ's tmux pane shell, shared by every process
        # started under it, so with no agent CLI to anchor on the caller is
        # the hook's parent when it leads no session, and what it started,
        # not the pane's other children (F852).
        write_proc(self.root, 70, "bash", "/tmp", ppid=1, sid=70)
        write_proc(self.root, 75, "bash", "/tmp", ppid=70, sid=70)
        write_proc(self.root, 71, "python3", LANE, ppid=75, sid=70)
        write_proc(self.root, 76, "sleep", "/tmp", ppid=75, sid=70)
        write_proc(self.root, 73, "sleep", "/tmp", ppid=70, sid=70)
        write_proc(self.root, 74, "bash", "/tmp", ppid=70, sid=70)
        self.procs = bash_guard.Procs(self.root, 71)
        self.allowed("kill 76")
        (refusal,) = self.refused("kill 73")
        self.assertIn("/tmp", refusal.message)
        self.refused("kill 74")
        self.refused("kill 70")
        self.assertTrue(any("no agent" in note for note in self.procs.notes))

    def test_a_backslash_escape_outside_the_safe_list_is_refused(self):
        # Opus r4: \d \A \Z \' and \` differ between glibc ERE and Python.
        for command in ("pkill 'sl\\d'", "pkill 'slee\\Zp'", "pkill \"a\\'b\"",
                        "pkill 'a\\`b'", "killall -r 'a\\Ab'"):
            with self.subTest(command=command):
                (refusal,) = self.refused(command)
                self.assertIn("cannot", refusal.message)
        self.allowed("pkill 'a\\.b'")
        self.allowed("pkill 'a\\(b\\)'")

    def test_a_killall_name_is_literal_unless_it_is_a_regex(self):
        # killall without -r compares the name whole (F852): `c++`, `x[y`
        # and `a\d` are not refused for their syntax (a lane-9 process
        # named `c++` or `x[y` is still refused).
        write_proc(self.root, 392, "x[y", MAIN + "/lanes/lane-9", sid=392)
        write_proc(self.root, 393, "c++", MAIN + "/lanes/lane-9", sid=393)
        for name in ("x[y", "c++"):
            with self.subTest(name=name):
                (refusal,) = self.refused("killall '%s'" % name)
                self.assertIn("lane-9", refusal.message)
        for command in ("killall 'a[b'", "killall '*x'", "killall 'a\\d'",
                        "killall 'g++'"):
            with self.subTest(command=command):
                self.allowed(command)
        (refusal,) = self.refused("killall -r 'a[b'")
        self.assertIn("cannot", refusal.message)

    def test_a_backslash_inside_a_bracket_is_refused(self):
        # In an ERE a backslash in a bracket is a literal, in Python it
        # escapes: `[\.]` and `a[\]]` differ.
        for command in ("pkill '[\\.]x'", "pkill 'a[\\]]'",
                        "killall -r 'a[^\\]b]'", "pkill '\\\\[\\]]'"):
            with self.subTest(command=command):
                (refusal,) = self.refused(command)
                self.assertIn("extended-regular-expression", refusal.message)
        self.allowed("pkill 'a\\.b[xy]'")
        self.allowed("pkill 'a\\[b\\]'")

    def test_a_long_bracket_run_is_refused_in_one_scan(self):
        # The scan reads a run of brackets as one match, so the count is 1
        # for this input (F852). It cannot show linearity in general. The
        # 100000 is only a long input: any run of two or more brackets
        # gives one match here, and a per-character scan gives one match
        # per character; 100003 is this input's length.
        word = "[" * 100000 + "\\x]"
        matches = list(bash_guard.BRACKET_SCAN.finditer(word))
        self.assertEqual(len(matches), 1)
        self.assertTrue(bash_guard.bracket_backslash(word))
        (refusal,) = self.refused("pkill '%s'" % word)
        self.assertIn("extended-regular-expression", refusal.message)

    def test_a_file_descriptor_before_a_redirect_is_not_a_pid(self):
        # Opus r2 S2: `kill PID 2>/dev/null` has the one PID.
        write_proc(self.root, 2, "kthreadd", "/", ppid=0, sid=0)
        write_proc(self.root, 300, "sleep", LANE, sid=300)
        self.allowed("kill 300 2>/dev/null")
        self.allowed("kill -9 300 2>&1")
        self.allowed("kill 300 1>/dev/null 2>&1")
        self.refused("kill 2")
        self.refused("kill 2 >/dev/null")
        self.refused("kill %d 2>/dev/null" % FOREIGN)

    def test_pgrep_only_looks_and_is_allowed(self):
        self.allowed("pgrep sleep")
        self.allowed("pgrep -af '^sleep 600'")

    def test_the_refusal_names_the_fix(self):
        (refusal,) = self.refused("kill %d" % FOREIGN)
        self.assertIn("Fix:", refusal.message)
        self.assertIn("owner", refusal.message)
        self.assertIn("your agent", refusal.message)

    def test_the_hook_exits_2_for_a_foreign_kill(self):
        err = io.StringIO()
        with mock.patch.object(bash_guard, "Procs", return_value=self.procs):
            code = bash_guard.main(
                io.StringIO(json.dumps(hook("kill %d" % FOREIGN))), err,
                {"CLAUDE_PROJECT_DIR": LANE, "HOME": HOME})
        self.assertEqual(code, 2)
        self.assertIn(KILL_OTHERS, err.getvalue())


class KillOrphanTest(unittest.TestCase):
    """A run whose owner is provably gone may be killed by anyone (Main's
    ruling of 2026-11-10, F838: otherwise an orphan, as in the 2026-10-07
    class, could be stopped only by russ), and the permission says which
    case applied."""

    def setUp(self):
        self.root = tempfile.mkdtemp(prefix="bash_guard_orphan_")
        self.addCleanup(shutil.rmtree, self.root, ignore_errors=True)
        self.procs = make_proc_table(self.root)
        self.lane11 = MAIN + "/lanes/lane-11"

    def decide(self, command):
        return decide(command, procs=self.procs)

    def test_a_run_whose_session_leader_is_gone_is_allowed_and_says_so(self):
        write_proc(self.root, 500, "loop.sh", self.lane11, ppid=501, sid=499)
        write_proc(self.root, 501, "bash", self.lane11, ppid=1, sid=499)
        self.assertEqual(self.decide("kill 500"), [])
        (note,) = self.procs.notes
        self.assertIn("500", note)
        self.assertIn("loop.sh", note)
        self.assertIn("lane-11", note)
        self.assertIn("session leader 499 is gone", note)

    def test_a_run_reparented_to_init_is_allowed_and_says_so(self):
        write_proc(self.root, 510, "loop.sh", self.lane11, ppid=1, sid=511)
        write_proc(self.root, 511, "bash", self.lane11, ppid=1, sid=511)
        self.assertEqual(self.decide("kill 510"), [])
        (note,) = self.procs.notes
        self.assertIn("reparented to init", note)

    def test_a_run_reparented_to_a_subreaper_is_allowed(self):
        write_proc(self.root, 520, "systemd", "/", ppid=1, sid=520)
        write_proc(self.root, 521, "loop.sh", self.lane11, ppid=520, sid=521)
        self.assertEqual(self.decide("kill 521"), [])
        self.assertIn("subreaper", self.procs.notes[0])

    def test_a_run_with_a_live_claude_in_its_session_is_not_an_orphan(self):
        write_proc(self.root, 530, "loop.sh", self.lane11, ppid=1, sid=531)
        write_proc(self.root, 531, "claude", self.lane11, ppid=1, sid=531)
        (refusal,) = self.decide("kill 530")
        self.assertEqual(refusal.rule, KILL_OTHERS)
        self.assertIn("lane-11", refusal.message)

    def test_an_agent_that_is_itself_the_live_owner_is_not_an_orphan(self):
        write_proc(self.root, 550, "claude", self.lane11, ppid=1, sid=550)
        self.assertEqual(len(self.decide("kill 550")), 1)

    def test_a_process_outside_every_lane_is_never_an_orphan(self):
        # A daemon reparented to init is not a run of ours.
        write_proc(self.root, 560, "cron", "/", ppid=1, sid=560)
        (refusal,) = self.decide("kill 560")
        self.assertEqual(refusal.rule, KILL_OTHERS)
        self.assertEqual(self.procs.notes, [])

    def test_another_users_orphan_is_not_an_orphan_of_ours(self):
        write_proc(self.root, 570, "loop.sh", self.lane11, ppid=1, sid=571)
        with mock.patch.object(self.procs, "uid_of",
                               return_value=os.getuid() + 1):
            (refusal,) = self.decide("kill 570")
        self.assertEqual(refusal.rule, KILL_OTHERS)

    def test_an_orphans_session_that_cannot_be_read_refuses(self):
        write_proc(self.root, 580, "loop.sh", self.lane11, ppid=1, sid=581)
        write_proc(self.root, 581, "bash", self.lane11, ppid=1, sid=581)
        os.unlink(os.path.join(self.root, "581", "cmdline"))
        os.mkdir(os.path.join(self.root, "581", "cmdline"))
        (refusal,) = self.decide("kill 580")
        self.assertIn("cannot", refusal.message)

    def test_a_pkill_of_an_orphan_and_an_own_process_is_allowed(self):
        write_proc(self.root, 590, "mytool", LANE, sid=590)
        write_proc(self.root, 591, "mytool", self.lane11, ppid=1, sid=592)
        write_proc(self.root, 592, "bash", self.lane11, ppid=1, sid=592)
        self.assertEqual(self.decide("pkill mytool"), [])
        self.assertEqual(len(self.procs.notes), 1)

    def test_a_pkill_that_also_hits_a_live_run_is_refused(self):
        write_proc(self.root, 600, "mytool", self.lane11, ppid=1, sid=601)
        write_proc(self.root, 601, "bash", self.lane11, ppid=1, sid=601)
        # 602 is a live run: its parent is alive and not an agent (an agent
        # with a process in the lane would make 600 not an orphan too).
        write_proc(self.root, 603, "bash", self.lane11, ppid=1, sid=603)
        write_proc(self.root, 602, "mytool", self.lane11, ppid=603, sid=603)
        (refusal,) = self.decide("pkill mytool")
        self.assertIn("602", refusal.message)
        self.assertNotIn("600 (", refusal.message)

    def test_an_agent_in_the_main_checkout_with_a_shell_in_the_lane(self):
        # Opus r2 S1: a subagent started by Main has the main checkout as
        # its directory and cd's into the lane; its shell, not it, is there.
        write_proc(self.root, 700, "claude", MAIN, ppid=1, sid=700)
        write_proc(self.root, 701, "bash", self.lane11, ppid=700, sid=701)
        write_proc(self.root, 702, "loop.sh", self.lane11, ppid=1, sid=703)
        (refusal,) = self.decide("kill 702")
        self.assertEqual(refusal.rule, KILL_OTHERS)
        self.assertIn("lane-11", refusal.message)

    def test_a_process_that_vanishes_during_the_agent_scan_is_skipped(self):
        # Opus nit: a half-gone /proc entry is not an unreadable one.
        os.makedirs(os.path.join(self.root, "730"))
        with open(os.path.join(self.root, "730", "cmdline"), "wb") as f:
            f.write(b"claude\0")
        write_proc(self.root, 731, "loop.sh", self.lane11, ppid=1, sid=732)
        write_proc(self.root, 732, "bash", self.lane11, ppid=1, sid=732)
        self.assertEqual(self.decide("kill 731"), [])

    def test_a_run_in_a_lane_with_a_live_agent_is_not_an_orphan(self):
        # Every Bash shell is its own session (measured: the shell's sid is
        # its own pid, its parent is Claude Code), so a backgrounded run
        # outlives its shell and is reparented. That is not an abandoned
        # run while an agent whose directory is the lane is alive (Opus r1).
        write_proc(self.root, 720, "claude", self.lane11, ppid=1, sid=720)
        write_proc(self.root, 721, "bazel", self.lane11, ppid=1, sid=722)
        (refusal,) = self.decide("kill 721")
        self.assertEqual(refusal.rule, KILL_OTHERS)
        self.assertIn("lane-11", refusal.message)
        self.assertEqual(self.procs.notes, [])

    def test_an_agent_of_another_lane_does_not_own_this_lane(self):
        write_proc(self.root, 725, "bazel", self.lane11, ppid=1, sid=726)
        self.assertEqual(self.decide("kill 725"), [])

    def test_an_npm_installed_claude_code_is_an_agent(self):
        write_proc(self.root, 730, "node", "/tmp", ppid=1, sid=731,
                   cmdline="node /usr/lib/node_modules/@anthropic-ai/"
                   "claude-code/cli.js")
        write_proc(self.root, 732, "loop.sh", self.lane11, ppid=1, sid=731)
        write_proc(self.root, 731, "bash", self.lane11, ppid=1, sid=731)
        (refusal,) = self.decide("kill 732")
        self.assertEqual(refusal.rule, KILL_OTHERS)

    def test_a_process_that_exits_while_it_is_judged_is_not_a_crash(self):
        self.assertIsNone(self.procs.orphan_case(
            999999, self.lane11 + "/x"))

    def test_the_bazel_server_of_a_live_lane_is_not_an_orphan(self):
        # The server is its own session leader under init, with the
        # workspace as its directory.
        write_proc(self.root, 740, "claude", self.lane11, ppid=1, sid=740)
        write_proc(self.root, 741, "java", self.lane11, ppid=1, sid=741)
        (refusal,) = self.decide("kill 741")
        self.assertEqual(refusal.rule, KILL_OTHERS)

    def test_a_test_run_in_the_output_base_belongs_to_its_servers_lane(self):
        # The incident's own kind of process: a Bazel test whose directory
        # is in the output base; its owner is the lane of its server.
        write_proc(self.root, 750, "claude", self.lane11, ppid=1, sid=750)
        write_proc(self.root, 751, "java", self.lane11, ppid=1, sid=751)
        write_proc(self.root, 752, "bash", "/out/base/sandbox/9/execroot",
                   ppid=751, sid=751)
        (refusal,) = self.decide("kill 752")
        self.assertIn("lane-11", refusal.message)

    def test_a_test_run_below_the_callers_server_is_the_callers(self):
        write_proc(self.root, 760, "java", LANE, ppid=1, sid=760)
        write_proc(self.root, 761, "bash", "/out/base/sandbox/9/execroot",
                   ppid=760, sid=760)
        self.assertEqual(self.decide("kill 761"), [])

    def test_the_hook_tells_the_agent_which_case_applied(self):
        write_proc(self.root, 610, "loop.sh", self.lane11, ppid=1, sid=611)
        write_proc(self.root, 611, "bash", self.lane11, ppid=1, sid=611)
        out, err = io.StringIO(), io.StringIO()
        with mock.patch.object(bash_guard, "Procs", return_value=self.procs):
            code = bash_guard.main(
                io.StringIO(json.dumps(hook("kill 610"))), err,
                {"CLAUDE_PROJECT_DIR": LANE, "HOME": HOME}, out)
        self.assertEqual((code, err.getvalue()), (0, ""))
        context = json.loads(out.getvalue())["hookSpecificOutput"][
            "additionalContext"]
        self.assertIn("610", context)
        self.assertIn("lane-11", context)
        self.assertIn("orphan", context)


class MainCheckoutTest(unittest.TestCase):

    def test_other_lane_and_subdirectory_of_a_lane_are_allowed(self):
        self.assertEqual(decide(GATE + "build //x", cwd=MAIN + "/lanes/lane-3"),
                         [])
        self.assertEqual(decide(GATE + "build //x", cwd=LANE + "/dcfs"), [])

    def test_a_subdirectory_of_the_main_checkout_is_refused(self):
        self.assertEqual(rules(decide(GATE + "build //x", cwd=MAIN + "/dcfs")),
                         [MAIN_CHECKOUT])

    def test_a_subagent_of_the_orchestrator_is_a_lane_agent(self):
        got = decide("bazel query //...", cwd=MAIN, project=MAIN,
                     agent_id="a1")
        self.assertEqual(rules(got), [MAIN_CHECKOUT])

    def test_the_orchestrator_may_run_bazel_in_the_main_checkout(self):
        self.assertEqual(
            decide(GATE + "test //x", cwd=MAIN, project=MAIN), [])

    def test_a_subagent_in_its_lane_is_allowed(self):
        self.assertEqual(
            decide("cd " + LANE + " && " + GATE + "test //x", cwd=MAIN,
                   project=MAIN, agent_id="a1"), [])

    def test_unknown_project_directory_is_allowed(self):
        got = bash_guard.decide(hook(GATE + "test //x", cwd=MAIN), None, HOME,
                                lambda path: True)
        self.assertEqual(got, [])


class ResetHardTest(unittest.TestCase):

    def test_the_tree_checked_is_the_one_the_reset_runs_in(self):
        seen = []
        decide("git reset --hard", dirty=True, dirty_paths=seen)
        decide("git -C /elsewhere reset --hard", dirty=True, dirty_paths=seen)
        decide("cd /tmp/wt && git reset --hard", dirty=True, dirty_paths=seen)
        self.assertEqual(seen, [LANE, "/elsewhere", "/tmp/wt"])

    def test_an_absolute_dash_c_needs_no_known_working_directory(self):
        seen = []
        got = decide('cd "$SOMEWHERE" && git -C /abs reset --hard',
                     dirty=True, dirty_paths=seen)
        self.assertEqual(rules(got), [RESET_HARD])
        self.assertEqual(seen, ["/abs"])
        got = bash_guard.decide(
            {"tool_name": "Bash",
             "tool_input": {"command": "git -C /abs reset --hard"}},
            LANE, HOME, lambda path: True)
        self.assertEqual(rules(got), [RESET_HARD])

    def test_a_relative_dash_c_with_unknown_directory_is_allowed(self):
        self.assertEqual(
            decide('cd "$SOMEWHERE" && git -C sub reset --hard', dirty=True),
            [])

    def test_the_tree_is_only_checked_for_a_reset_hard(self):
        seen = []
        decide("git status && ls", dirty=True, dirty_paths=seen)
        self.assertEqual(seen, [])


class GitDirtyTest(unittest.TestCase):

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = tmp.name
        for args in (["init", "-q"],
                     ["config", "user.email", "t@example.com"],
                     ["config", "user.name", "t"],
                     ["config", "commit.gpgsign", "false"]):
            self.git(*args)
        self.write("tracked", "one\n")
        self.git("add", "tracked")
        self.git("commit", "-q", "-m", "first")

    def git(self, *args):
        subprocess.run(["git", "-C", self.dir, *args], check=True)

    def write(self, name, text):
        with open(os.path.join(self.dir, name), "w", encoding="utf-8") as f:
            f.write(text)

    def test_clean_tree_is_not_dirty(self):
        self.assertFalse(bash_guard.git_tree_is_dirty(self.dir))

    def test_modified_tracked_file_is_dirty(self):
        self.write("tracked", "two\n")
        self.assertTrue(bash_guard.git_tree_is_dirty(self.dir))

    def test_staged_change_is_dirty(self):
        self.write("tracked", "two\n")
        self.git("add", "tracked")
        self.assertTrue(bash_guard.git_tree_is_dirty(self.dir))

    def test_untracked_file_survives_a_reset_so_it_is_not_dirty(self):
        self.write("new", "x\n")
        self.assertFalse(bash_guard.git_tree_is_dirty(self.dir))

    def test_a_directory_that_is_not_a_repository_is_not_dirty(self):
        # The directory must not look for a repository above itself: git
        # does not search above GIT_CEILING_DIRECTORIES (git(1),
        # "Environment Variables", https://git-scm.com/docs/git).
        with tempfile.TemporaryDirectory() as other:
            with mock.patch.dict(os.environ, {
                    "GIT_CEILING_DIRECTORIES": os.path.dirname(other)}):
                self.assertFalse(bash_guard.git_tree_is_dirty(other))
        self.assertFalse(bash_guard.git_tree_is_dirty(self.dir + "/missing"))

    def test_that_test_does_not_depend_on_where_tmpdir_is(self):
        # A worker's TMPDIR is inside its lane, a repository that is dirty
        # while the worker works (F231): the test above must pass there too.
        self.write("tracked", "two\n")
        self.assertTrue(bash_guard.git_tree_is_dirty(self.dir))
        with mock.patch.dict(os.environ, {"TMPDIR": self.dir}), \
                mock.patch.object(tempfile, "tempdir", None):
            self.test_a_directory_that_is_not_a_repository_is_not_dirty()


class BazelCacheIsNotGuardedTest(unittest.TestCase):
    """No rule guards the Bazel cache (F857).

    A read or a copy-out of a cache path is allowed, and so is a write: a
    write costs only a rebuild.
    """

    def test_a_read_of_a_cache_path_is_allowed(self):
        for command in (
                "cat ~/.cache/bazel/_bazel_russ/abc/x",
                "cat bazel-testlogs/tools/foo_test/test.log",
                "head -5 bazel-testlogs/a/test.log",
                "grep -r foo bazel-testlogs/",
                "grep 'bazel-testlogs' tools/agents/foreman.py",
                "find ~/.cache/bazel -name x",
                "ls $HOME/.cache/bazel",
                "cp ~/.cache/bazel/x .review/x.dat",
                "cd ~/.cache/bazel && ls",
                'bash -c "cat ~/.cache/bazel/x"',
        ):
            with self.subTest(command=command):
                self.assertEqual(decide(command), [])

    def test_a_write_to_a_cache_path_is_allowed(self):
        for command in ("rm ~/.cache/bazel/x", "echo x > ~/.cache/bazel/y",
                        "mv ~/.cache/bazel/x /tmp/x"):
            with self.subTest(command=command):
                self.assertEqual(decide(command), [])


class DirectTestRunTest(unittest.TestCase):

    def test_the_message_points_to_bazel_test(self):
        found = decide("python3 tools/agents/api_credit_test.py")
        self.assertEqual(rules(found), [DIRECT_TEST])
        self.assertIn("api_credit_test.py", found[0].message)
        self.assertIn("bazel_gate.py bazel test //", found[0].message)

    def test_a_test_binary_is_refused_whatever_its_directory(self):
        for command in ("./x_test", "bazel-bin/x_test", "/abs/dir/x_test"):
            with self.subTest(command=command):
                self.assertEqual(rules(decide(command)), [DIRECT_TEST])

    def test_each_run_of_a_pipeline_is_refused(self):
        found = decide("python3 a_test.py | python3 b_test.py")
        self.assertEqual(rules(found), [DIRECT_TEST, DIRECT_TEST])

    def test_monitor_is_judged_like_bash(self):
        self.assertEqual(
            rules(decide("python3 tools/x_test.py", tool="Monitor")),
            [DIRECT_TEST])

    def test_the_summary_names_the_bazel_route(self):
        sentence = bash_guard.RULE_SUMMARY.get(DIRECT_TEST, "")
        self.assertIn("bazel_gate.py bazel test", sentence)


class RuleSummaryTest(unittest.TestCase):

    def test_every_rule_has_a_summary_for_the_workers_instructions(self):
        # foreman.py gives the summaries to every worker (F236).
        self.assertEqual(set(bash_guard.RULE_SUMMARY),
                         set(bash_guard.RULE_FILE))

    def test_the_pipe_summary_names_every_pager_bash_guard_refuses(self):
        for pager in bash_guard.PAGERS:
            self.assertIn("`%s`" % pager,
                          bash_guard.RULE_SUMMARY["rule-no-pipe-bazel"])


class MainEntryTest(unittest.TestCase):

    def run_main(self, text, project=LANE):
        err = io.StringIO()
        code = bash_guard.main(io.StringIO(text), err,
                               {"CLAUDE_PROJECT_DIR": project, "HOME": HOME})
        return code, err.getvalue()

    def test_a_refusal_exits_2_with_the_messages_on_stderr(self):
        code, err = self.run_main(json.dumps(hook("pkill -f bazel")))
        self.assertEqual(code, 2)
        self.assertIn(PKILL, err)
        self.assertIn(bash_guard.RULE_FILE[PKILL], err)
        self.assertIn("Fix:", err)

    def test_every_refusal_of_a_command_is_on_stderr(self):
        code, err = self.run_main(json.dumps(
            hook("cd " + MAIN + " && bazel run --config=fast //x")))
        self.assertEqual(code, 2)
        self.assertIn(MAIN_CHECKOUT, err)
        self.assertIn(RUN_FAST, err)

    def test_an_allowed_command_exits_0_silently(self):
        code, err = self.run_main(json.dumps(hook(GATE + "test //x")))
        self.assertEqual((code, err), (0, ""))

    CONTRACT = ("hook input unreadable: the harness's PreToolUse contract "
                "changed; see tools/agents/bash_guard.py main")

    def test_malformed_input_is_refused_naming_the_cause(self):
        # Unreadable input means the harness changed its contract, and then
        # every guard is silently off (Main, F813): fail closed, loudly.
        for text in ("", "not json", "[1]", "null"):
            with self.subTest(text=text):
                code, err = self.run_main(text)
                self.assertEqual(code, 2)
                self.assertIn(self.CONTRACT, err)
                self.assertLessEqual(len(err.splitlines()), 1)

    def test_undecodable_input_is_refused_naming_the_cause(self):
        stdin = io.TextIOWrapper(io.BytesIO(b"\xff"), encoding="utf-8")
        err = io.StringIO()
        code = bash_guard.main(stdin, err, {"HOME": HOME})
        self.assertEqual(code, 2)
        self.assertIn(self.CONTRACT, err.getvalue())

    def test_a_command_under_a_renamed_tool_name_key_exits_2(self):
        code, err = self.run_main(json.dumps(
            {"tool": "Bash", "tool_input": {"command": "pkill -f x"}}))
        self.assertEqual(code, 2)
        self.assertIn("tool_name", err)

    def test_input_nested_past_the_recursion_limit_is_refused(self):
        code, err = self.run_main("[" * 100000)
        self.assertEqual(code, 2)
        self.assertIn(self.CONTRACT, err)

    def test_input_too_large_to_hold_is_refused(self):
        err = io.StringIO()
        with mock.patch.object(bash_guard.json, "load",
                               side_effect=MemoryError()):
            code = bash_guard.main(io.StringIO("{}"), err, {"HOME": HOME})
        self.assertEqual(code, 2)
        self.assertIn(self.CONTRACT, err.getvalue())

    def test_input_that_cannot_be_read_is_refused_too(self):
        class Broken(io.StringIO):
            def read(self, *args):
                raise OSError("closed")

        err = io.StringIO()
        code = bash_guard.main(Broken(), err, {"HOME": HOME})
        self.assertEqual(code, 2)
        self.assertIn(self.CONTRACT, err.getvalue())

    def test_a_guard_that_raises_refuses_naming_the_cause(self):
        err = io.StringIO()
        with mock.patch.object(bash_guard, "decide",
                               side_effect=RuntimeError("boom")):
            code = bash_guard.main(io.StringIO(json.dumps(hook("ls"))), err,
                                   {"CLAUDE_PROJECT_DIR": LANE, "HOME": HOME})
        self.assertEqual(code, 2)
        self.assertIn("RuntimeError", err.getvalue())
        self.assertIn("boom", err.getvalue())

    def test_no_project_directory_in_the_environment_is_allowed(self):
        err = io.StringIO()
        code = bash_guard.main(
            io.StringIO(json.dumps(hook(GATE + "test //x", cwd=MAIN))), err,
            {"HOME": HOME})
        self.assertEqual((code, err.getvalue()), (0, ""))


class KillReminderTest(unittest.TestCase):

    REMINDER = ("Stop a process only by its exact, checked PID (AGENTS.md, "
                "\"Kill only your own processes\").")

    def test_the_reminder_is_the_rule_and_where_it_is_written(self):
        self.assertEqual(self.REMINDER,
                         bash_guard.kill_reminder(hook("kill 123")))

    def test_only_a_kill_or_pkill_command_gets_it(self):
        cases = [
            ("sudo kill -TERM 123", True),
            ("pkill -x claude", True),
            ("kill 123 && kill 456", True),
            ("echo 'kill", False),
            ("echo kill --session x", False),
            ("echo hi", False),
            # The dispatch and merge moments of the old checklist are gone.
            ("python3 -I tools/agents/foreman.py --step x", False),
            ("tools/agents/merge_lane --lane 1", False),
            ("opencode run --session ses_x hello", False),
        ]
        for command, wanted in cases:
            with self.subTest(command=command):
                self.assertEqual(
                    self.REMINDER if wanted else "",
                    bash_guard.kill_reminder(hook(command)))
        self.assertEqual("", bash_guard.kill_reminder(
            hook("kill 1", tool="Edit")))
        self.assertEqual("", bash_guard.kill_reminder(
            {"tool_name": "Bash"}))

    def test_context_is_json_on_stdout_without_a_permission_decision(self):
        output = io.StringIO()
        err = io.StringIO()
        data = hook("kill 123")
        # The kill rule reads the process table: on the machine's own /proc
        # process 123 may be anyone's (a CI runner's was, and the kill was
        # refused), so the table is a made one where 123 is the caller's.
        with tempfile.TemporaryDirectory() as root:
            procs = make_proc_table(root)
            write_proc(root, 123, "sleep", LANE, ppid=CALLER_CLI,
                       sid=CALLER_CLI)
            with mock.patch.object(bash_guard, "Procs", return_value=procs):
                code = bash_guard.main(io.StringIO(json.dumps(data)),
                                       err, {}, stdout=output)
        self.assertEqual(code, 0)
        self.assertEqual(err.getvalue(), "")
        self.assertEqual(json.loads(output.getvalue()), {"hookSpecificOutput": {
            "hookEventName": "PreToolUse",
            "additionalContext": self.REMINDER}})

    def test_an_existing_refusal_still_blocks_without_context_json(self):
        output = io.StringIO()
        err = io.StringIO()
        code = bash_guard.main(io.StringIO(json.dumps(hook("pkill -f bazel"))),
                               err, {}, stdout=output)
        self.assertEqual(code, 2)
        self.assertEqual(output.getvalue(), "")
        self.assertIn(PKILL, err.getvalue())


class SelfCheckTest(unittest.TestCase):
    """The gate is not vacuous: each rule has a refused fixture."""

    def test_every_rule_has_a_refused_fixture(self):
        self.assertEqual(sorted(bash_guard.RULE_FILE), sorted(ALL_RULES))
        for rule in ALL_RULES:
            with self.subTest(rule=rule):
                self.assertTrue([c for c, r in REFUSED if r == rule])

    def test_an_obedient_twin_differs_from_its_refused_command(self):
        # The allowed fixtures with a dirty tree or a pipe are only a test if
        # their refused counterpart is refused on the same inputs.
        self.assertTrue(decide("git reset --hard", dirty=True))
        self.assertFalse(decide("git reset --hard", dirty=False))
        self.assertTrue(decide(GATE + "test //x | tail -1 && ls"))
        self.assertFalse(decide("set -o pipefail && "
                                + GATE + "test //x | tail -1 && ls"))


class RealDocsTest(unittest.TestCase):
    """The messages cite rule files that exist, and the hook is registered."""

    def read(self, *parts):
        with open(os.path.join(REAL["root"], *parts), encoding="utf-8") as f:
            return f.read()

    def test_every_cited_rule_file_has_the_rules_id(self):
        for rule, path in bash_guard.RULE_FILE.items():
            with self.subTest(rule=rule):
                self.assertIn("\nid: %s\n" % rule,
                              self.read(*path.split("/")))

    def test_settings_register_the_hook_on_every_command_tool(self):
        # A matcher of letters, `|` and `,` is a list of exact tool names
        # (the hooks reference, "Matcher patterns"); each tool that runs a
        # shell command must reach bash_guard.
        settings = json.loads(self.read(".claude", "settings.json"))
        groups = settings["hooks"]["PreToolUse"]
        for tool in bash_guard.COMMAND_TOOLS:
            with self.subTest(tool=tool):
                commands = [
                    h["command"] for g in groups
                    if tool in re.split(r"[|,]", g["matcher"])
                    for h in g["hooks"]]
                self.assertTrue([c for c in commands if "bash_guard.py" in c])

    def test_the_hook_blocks_the_call_when_it_fails(self):
        # onFailure "block" (the hooks reference, "Block the action when a
        # hook fails"): without it an import failure, python3 not starting
        # or a timeout lets the command run (Opus r1 on F813).
        groups = json.loads(self.read(".claude", "settings.json"))[
            "hooks"]["PreToolUse"]
        ours = [h for g in groups for h in g["hooks"]
                if "bash_guard.py" in h["command"]]
        self.assertEqual(len(ours), 1)
        self.assertEqual(ours[0].get("onFailure"), "block")

    def test_the_hooks_run_the_main_checkouts_guards(self):
        # russ, 2026-11-19, on making the hooks run the main checkout's copy
        # of the guards: "Go ahead and make the change yourself". A lane's
        # copy can be stale (F1108 reached a session only after its checkout
        # was rebased) or half edited (F1132), so the command reaches the
        # main checkout, the directory above lanes/, from a lane, a lane's
        # .gate tree or the main checkout itself. The shell's own parameter
        # expansion runs; printf stands in for python3 -I.
        groups = json.loads(self.read(".claude", "settings.json"))[
            "hooks"]["PreToolUse"]
        for script in ("bash_guard.py",):
            command = [h["command"] for g in groups for h in g["hooks"]
                       if script in h["command"]][0]
            shown = command.replace("python3 -I ", "printf %s ", 1)
            # A main checkout whose path has a space stays one argument. If
            # the quotes were lost, the shell would split the path at the
            # space and printf would print the pieces joined with no space,
            # so the expected path would not match.
            for main, project in (
                    ("/r/dcfs", "/r/dcfs"),
                    ("/r/dcfs", "/r/dcfs/lanes/lane-7"),
                    ("/r/dcfs", "/r/dcfs/lanes/lane-7.gate"),
                    ("/r/dc fs", "/r/dc fs/lanes/lane-7")):
                with self.subTest(script=script, project=project):
                    done = subprocess.run(
                        ["sh", "-c", shown], capture_output=True, text=True,
                        check=True, env={"CLAUDE_PROJECT_DIR": project})
                    self.assertEqual(done.stdout,
                                     main + "/tools/agents/" + script)


class EntryPointTest(unittest.TestCase):
    """The program settings.json runs, `python3 -I bash_guard.py`."""

    def run_program(self, stdin):
        script = os.path.join(
            os.path.dirname(os.path.abspath(bash_guard.__file__)),
            "bash_guard.py")
        return subprocess.run([sys.executable, "-I", script], input=stdin,
                              capture_output=True, text=True, check=False,
                              env={"HOME": HOME}, timeout=60)

    def run_with_broken(self, module, command, source="def broken(:\n"):
        """Runs the hook beside a copy of tools/agents with `module` broken.

        `module` is replaced by `source`; none is when module is None.
        """
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        agents = os.path.dirname(os.path.abspath(bash_guard.__file__))
        for name in os.listdir(agents):
            if name.endswith(".py"):
                shutil.copyfile(os.path.join(agents, name),
                                os.path.join(scratch.name, name))
        if module is not None:
            with open(os.path.join(scratch.name, module + ".py"), "w",
                      encoding="utf-8") as out:
                out.write(source)
        return subprocess.run(
            [sys.executable, "-I", os.path.join(scratch.name, "bash_guard.py")],
            input=json.dumps(hook(command)), capture_output=True, text=True,
            check=False, env={"HOME": HOME, "CLAUDE_PROJECT_DIR": LANE},
            timeout=60)

    def test_with_nothing_broken_the_copied_hook_imports_bazel_gate(self):
        # The control: `bazel version` is allowed only by bazel_gate's
        # NO_ACTION, so this passes only if the copy imported it.
        done = self.run_with_broken(None, "bazel version")
        self.assertEqual((done.returncode, done.stderr), (0, ""))

    def test_a_module_the_hook_imports_that_does_not_import_leaves_it(
            self):
        # F1132: the hook runs the main checkout's copy, so a dirty or
        # half-edited bazel_gate there must not make every Bash call in
        # every lane refuse: the rules that need no import stay in force.
        for module in ("bazel_gate",):
            allowed = self.run_with_broken(module, "git status")
            self.assertEqual((allowed.returncode, allowed.stderr), (0, ""),
                             module)
            refused = self.run_with_broken(module, "pkill -f bazel")
            self.assertEqual(refused.returncode, 2, module)
            self.assertIn(PKILL, refused.stderr, module)
            self.assertNotIn("Traceback", refused.stderr, module)

    def test_a_wrapped_call_under_the_stand_in_is_judged_by_its_rules(self):
        # A wrapped call is not refused for the missing gate (it cannot
        # start Bazel without bazel_gate.py), but its other rules hold.
        gated = "python3 -I tools/agents/bazel_gate.py bazel "
        done = self.run_with_broken("bazel_gate", gated + "test //x")
        self.assertEqual((done.returncode, done.stderr), (0, ""))
        done = self.run_with_broken(
            "bazel_gate", gated + "run --config=fast //x")
        self.assertEqual(done.returncode, 2)
        self.assertIn(RUN_FAST, done.stderr)
        self.assertNotIn("rule-parallelism-and-budget", done.stderr)

    def test_under_the_stand_in_no_bazel_command_is_free(self):
        # The stand-in has no NO_ACTION set, so even `bazel shutdown`, which
        # the real gate lets through unwrapped, is refused.
        done = self.run_with_broken("bazel_gate", "bazel shutdown")
        self.assertEqual(done.returncode, 2)
        self.assertIn("rule-parallelism-and-budget", done.stderr)

    # F1132: SystemExit at import is caught like any other failure.
    def test_a_module_that_exits_at_import_leaves_the_hook_judging(self):
        for command, code in (("git status", 0), ("pkill -f bazel", 2)):
            done = self.run_with_broken(
                "bazel_gate", command, "import sys\nsys.exit(0)\n")
            self.assertEqual(done.returncode, code, command)

    # F1132: when bazel_gate fails to import, the refusal names the module.
    def test_without_bazel_gate_an_ungated_bazel_is_refused_naming_it(self):
        for module in ("bazel_gate",):
            done = self.run_with_broken(module, "bazel test //x")
            self.assertEqual(done.returncode, 2, module)
            self.assertIn("rule-parallelism-and-budget", done.stderr, module)
            self.assertIn("did not import", done.stderr, module)
            self.assertIn("SyntaxError", done.stderr, module)
            self.assertIn("repair the module", done.stderr, module)

    def test_deeply_nested_input_exits_2_not_with_a_traceback(self):
        done = self.run_program("[" * 100000)
        self.assertEqual(done.returncode, 2)
        self.assertNotIn("Traceback", done.stderr)


class RealProcTest(unittest.TestCase):
    """The process table as the kernel writes it, not as write_proc fakes it
    (F852): the fakes could drift from /proc/PID/stat and cwd."""

    def test_the_real_proc_entry_of_this_process_reads_as_the_fakes_do(self):
        procs = bash_guard.Procs("/proc")
        self.assertEqual(procs.stat(os.getpid()),
                         (os.getppid(), os.getsid(0)))
        self.assertEqual(procs.cwd(os.getpid()), os.getcwd())

    def test_the_caller_of_this_process_is_what_its_ancestors_say(self):
        # Never skipped: under an agent CLI the caller is that agent, else
        # the fallback, and either way the table is the real one.
        procs = bash_guard.Procs("/proc")
        agents = [pid for pid in procs.ancestors(os.getpid())
                  if bash_guard.AGENT_CLI.search(
                      procs.command_line(pid) or "")]
        session, top = procs.caller()
        if agents:
            self.assertEqual(top, agents[0])
            self.assertEqual(
                session, agents[0] if os.getsid(agents[0]) == agents[0]
                else None)
            self.assertFalse(any("no agent" in n for n in procs.notes))
            return
        parent = os.getppid()
        led = os.getsid(parent) == parent
        self.assertEqual(top, None if led else parent)
        self.assertIsNone(session)
        self.assertTrue(any("no agent" in note for note in procs.notes))


def main():
    rest = []
    for arg in sys.argv[1:]:
        if arg.startswith("anchor="):
            REAL["root"] = os.path.dirname(
                os.path.abspath(arg[len("anchor="):]))
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
