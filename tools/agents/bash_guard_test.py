# SPDX-License-Identifier: MIT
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
BAZEL_CACHE = "rule-no-bash-bazel-cache"
DIRECT_TEST = "rule-no-direct-test-run"
ALL_RULES = [PKILL, MAIN_CHECKOUT, RUN_FAST, RESET_HARD, PIPE_BAZEL, ADMISSION,
             BAZEL_CACHE, DIRECT_TEST]
GATE = "python3 -I tools/agents/bazel_gate.py "

REAL = {}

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
    # The F207-cov incident, as the worker ran it.
    ("cp ~/.cache/bazel/_bazel_russ/abc/execroot/_main/bazel-out/k8-fastbuild"
     "/testlogs/tools/foo_test/coverage.dat .review/", BAZEL_CACHE),
    ("cp ~/.cache/bazel/_bazel_russ/abc/execroot/_main/bazel-out/_coverage/"
     "_coverage_report.dat .review/x.dat", BAZEL_CACHE),
    ("find ~/.cache/bazel -name x", BAZEL_CACHE),
    ("find /home/russ/.cache/bazel/_bazel_russ -name '*.dat'", BAZEL_CACHE),
    ("grep -r foo bazel-testlogs/", BAZEL_CACHE),
    ("grep foo ./bazel-testlogs/tools/foo_test/test.log", BAZEL_CACHE),
    ("cat bazel-testlogs/tools/foo_test/test.log", BAZEL_CACHE),
    ("ls $HOME/.cache/bazel", BAZEL_CACHE),
    ("ls ${HOME}/.cache/bazel/_bazel_russ", BAZEL_CACHE),
    ('ls "$HOME/.cache/bazel"', BAZEL_CACHE),
    ("ls ~/.cache/bazel/", BAZEL_CACHE),
    ("mv ~/.cache/bazel/x /tmp/x", BAZEL_CACHE),
    ("cp x ~/.cache/bazel/y", BAZEL_CACHE),
    ("head -5 bazel-testlogs/a/test.log", BAZEL_CACHE),
    ("tail -n 20 bazel-testlogs/a/test.log", BAZEL_CACHE),
    ("less bazel-testlogs/a/test.log", BAZEL_CACHE),
    ("rg foo ~/.cache/bazel", BAZEL_CACHE),
    ("sed -n 1,5p bazel-testlogs/a/test.log", BAZEL_CACHE),
    ("awk '{print}' bazel-testlogs/a/test.log", BAZEL_CACHE),
    ("tar tf ~/.cache/bazel/x.tar", BAZEL_CACHE),
    ("wc -l bazel-testlogs/a/test.log", BAZEL_CACHE),
    ("diff bazel-testlogs/a/test.log .review/a.log", BAZEL_CACHE),
    ("sort < bazel-testlogs/a/test.log", BAZEL_CACHE),
    ("sort <bazel-testlogs/a/test.log", BAZEL_CACHE),
    ("echo x > ~/.cache/bazel/y", BAZEL_CACHE),
    ("echo x >> bazel-testlogs/y", BAZEL_CACHE),
    ("cat bazel-testlogs/a/test.log | grep FAIL", BAZEL_CACHE),
    ("cd x && cat bazel-testlogs/a/test.log && ls", BAZEL_CACHE),
    ("ls; find ~/.cache/bazel -name x", BAZEL_CACHE),
    ("FOO=1 cat bazel-testlogs/a/test.log", BAZEL_CACHE),
    ("time cat bazel-testlogs/a/test.log", BAZEL_CACHE),
    ("grep --include=*.log -r x --exclude-dir=y bazel-testlogs", BAZEL_CACHE),
    ("tar -C ~/.cache/bazel -cf x.tar .", BAZEL_CACHE),
    ("cp --target-directory=.review ~/.cache/bazel/x", BAZEL_CACHE),
    ("cp ~/.cache/bazel/x .review/ 2>&1", BAZEL_CACHE),
    ("cd ~/.cache/bazel && ls", BAZEL_CACHE),
    ("cd bazel-testlogs/tools && cat foo_test/test.log", BAZEL_CACHE),
    ("git commit -m x bazel-testlogs/a", BAZEL_CACHE),
    ("echo ok && cp a.dat ~/.cache/bazel/b", BAZEL_CACHE),
    # Relative forms resolve against the directory and `..` is normalised.
    ("cd ~/.cache && cat bazel/_bazel_russ/x", BAZEL_CACHE),
    ("cat ~/.cache/x/../bazel/y", BAZEL_CACHE),
    ("cat bazel-testlogs/../bazel-testlogs/x", BAZEL_CACHE),
    ("cd $HOME/.cache && ls bazel", BAZEL_CACHE),
    # A path with a space in it is still a path.
    ('cat "$HOME/.cache/bazel/_bazel_russ/a b"', BAZEL_CACHE),
    ('cat "bazel-testlogs/x y/test.log"', BAZEL_CACHE),
    ('cat "/home/russ/.cache/bazel/a b"', BAZEL_CACHE),
    ('cat "./bazel-testlogs/a b"', BAZEL_CACHE),
    # A redirection on a Bazel command is refused too.
    ("bazel test //x >| ~/.cache/bazel/x.log", BAZEL_CACHE),
    (GATE + "test //x > bazel-testlogs/x.log 2>&1", BAZEL_CACHE),
    # A cache read inside a shell string.
    ('bash -c "cat ~/.cache/bazel/x"', BAZEL_CACHE),
    ("sh -c 'cat bazel-testlogs/a'", BAZEL_CACHE),
    ("zsh -ec 'ls ~/.cache/bazel'", BAZEL_CACHE),
    ('bash -c "echo hi && cat bazel-testlogs/a"', BAZEL_CACHE),
    ('eval "cat bazel-testlogs/a"', BAZEL_CACHE),
    ("eval cat bazel-testlogs/a", BAZEL_CACHE),
    # A glob the shell can expand into the cache.
    ("cat ~/.cache/b*/x", BAZEL_CACHE),
    ("cat ~/.cache/bazel*/x", BAZEL_CACHE),
    ("cat bazel-test*/x", BAZEL_CACHE),
    ("ls ~/.cache/*", BAZEL_CACHE),
    ("cat bazel-testlog?/a", BAZEL_CACHE),
    # echo and printf feed a path to the next command in a pipeline.
    ("echo ~/.cache/bazel/x | xargs cat", BAZEL_CACHE),
    ("echo bazel-testlogs/a | xargs cat", BAZEL_CACHE),
    ("printf '%s\\n' ~/.cache/bazel/x | xargs cat", BAZEL_CACHE),
    ("ls | echo bazel-testlogs/a", BAZEL_CACHE),
    # A redirection on a command with no words.
    ("true && > ~/.cache/bazel/x", BAZEL_CACHE),
    ("> bazel-testlogs/x", BAZEL_CACHE),
    ("< bazel-testlogs/x", BAZEL_CACHE),
    # Only a cluster that ends in m takes a message.
    ("git diff -mp ~/.cache/bazel/x", BAZEL_CACHE),
    # ~name is that user's home.
    ("cat ~root/.cache/bazel/x", BAZEL_CACHE),
    ("cat ~russ/.cache/bazel/x", BAZEL_CACHE),
    # A quoted word with no white space is indistinguishable from a path.
    ('grep "bazel-testlogs" tools/agents/foreman.py', BAZEL_CACHE),
    ("grep 'bazel-testlogs' tools/agents/foreman.py", BAZEL_CACHE),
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
]

# (command, dirty), run in the lane: all allowed.
ALLOWED = [
    ("pgrep -f '^bazel\\(name\\)'", False),
    ("pkill -f 'ba[z]el'", False),
    ("pkill bazel", False),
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
    # rule-no-bash-bazel-cache: bazel takes such paths as flags.
    ("bazel --output_base=$HOME/.cache/bazel/x info", False),
    ("bazelisk --output_base=~/.cache/bazel/x info", False),
    (GATE + "info output_base --output_base=~/.cache/bazel/_x", False),
    (GATE + "test //x --symlink_prefix=bazel-testlogs/", False),
    (GATE + "bazel test //x >| .review/x.log 2>&1", False),
    ("cd ~/.cache && " + GATE + "info", False),
    ("cd bazel-testlogs/x && " + GATE + "info", False),
    ("cd ~/.cache/bazel", False),
    # Text, not a path: echo, printf, messages, white space in the word.
    ("echo bazel-testlogs/a/test.log", False),
    ("echo 'see ~/.cache/bazel for the logs'", False),
    ('printf "%s\\n" ~/.cache/bazel', False),
    ('git commit -m "read bazel-testlogs with Read only"', False),
    ("git commit -m bazel-testlogs", False),
    ("git commit --message=bazel-testlogs", False),
    ("git commit -am 'F272: refuse cat of ~/.cache/bazel files'", False),
    ('gh pr create --title "x" --body "cat bazel-testlogs/a is refused"',
     False),
    ("gh issue comment 3 -b bazel-testlogs", False),
    ("grep 'under ~/.cache/bazel' docs/plan/followups.tsv", False),
    ("grep -rn bazel-testlogs-notes docs", False),
    # Look-alikes: a different path component.
    ("cat my-bazel-testlogs-notes.txt", False),
    ("cat bazel-testlogs-old/x", False),
    ("cat xbazel-testlogs/x", False),
    ("ls ~/.cache/bazelisk", False),
    ("ls ~/.cache/bazel-old/x", False),
    ("ls ~/.cache/bazel.bak", False),
    ("ls ~/.cache/not-bazel/x", False),
    ("ls ~/.cache", False),
    ("ls ~/bazel", False),
    ("ls .cache", False),
    ("ls bazel-bin/tools bazel-out/x", False),
    ("cat .review/F272-red.log", False),
    ("sort < .review/a.log > .review/b.log", False),
    # Relative and `..` look-alikes, and text with white space.
    ("cat ~/.cache/x/y/../../bazelisk", False),
    ("cd ~/.cache && cat bazelisk/x", False),
    ('cat "my notes on bazel-testlogs/x"', False),
    ("grep 'see bazel-testlogs for more' docs/x.md", False),
    # Shell strings with no cache path, globs that cannot reach it, a
    # redirect-only command elsewhere, and echo outside a pipeline.
    ('bash -c "cat docs/x.md"', False),
    ("bash script.sh", False),
    ("sh -c 'echo hi && ls'", False),
    ('eval "ls docs"', False),
    ("ls *", False),
    ("ls b*", False),
    ("cat docs/*/x.md", False),
    ("true && > .review/x", False),
    ("git diff -mp docs/a", False),
    ("cat ~root/.cache/other/x", False),
    ("echo ~/.cache/bazel/x", False),
    ("echo hi | cat", False),
    # Unparseable commands are allowed.
    ("cat 'bazel-testlogs/a", False),
    ("cat <<EOF\nbazel-testlogs/a\nEOF", False),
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
]


def hook(command, cwd=LANE, tool="Bash", agent_id=None):
    data = {"hook_event_name": "PreToolUse", "tool_name": tool, "cwd": cwd,
            "tool_input": {"command": command}}
    if agent_id:
        data["agent_id"] = agent_id
    return data


def decide(command, cwd=LANE, project=LANE, agent_id=None, dirty=False,
           tool="Bash", dirty_paths=None):

    def tree_is_dirty(path):
        if dirty_paths is not None:
            dirty_paths.append(path)
        return dirty

    return bash_guard.decide(hook(command, cwd, tool, agent_id), project, HOME,
                             tree_is_dirty)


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
        moments = bash_guard.checklist_moments(hook("kill 1", tool="Monitor"))
        self.assertNotEqual(moments, [])
        self.assertEqual(moments, bash_guard.checklist_moments(hook("kill 1")))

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


class BazelCacheTest(unittest.TestCase):

    def test_the_message_names_the_path_and_the_tool_to_use(self):
        found = decide("cat bazel-testlogs/a/test.log")
        self.assertEqual(rules(found), [BAZEL_CACHE])
        self.assertIn("bazel-testlogs/a/test.log", found[0].message)
        self.assertIn("Read or Grep", found[0].message)

    def test_a_pipeline_is_refused_once_per_command(self):
        found = decide("cat bazel-testlogs/a | cp ~/.cache/bazel/b c")
        self.assertEqual(rules(found), [BAZEL_CACHE, BAZEL_CACHE])

    def test_a_cache_directory_other_than_the_users_is_refused(self):
        self.assertEqual(rules(decide("ls /root/.cache/bazel/x")),
                         [BAZEL_CACHE])

    def test_a_command_run_inside_the_cache_is_refused(self):
        # `cd` is allowed, so a later command's relative paths are not.
        self.assertEqual(rules(decide("cat test.log",
                                      cwd=HOME + "/.cache/bazel/x")),
                         [BAZEL_CACHE])
        self.assertEqual(decide(GATE + "info", cwd=HOME + "/.cache/bazel"),
                         [])

    def test_the_summary_names_the_path_and_the_tool(self):
        sentence = bash_guard.RULE_SUMMARY[BAZEL_CACHE]
        self.assertIn("~/.cache/bazel", sentence)
        self.assertIn("bazel-testlogs", sentence)
        self.assertIn("Read or Grep", sentence)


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


class ChecklistContextTest(unittest.TestCase):

    def test_matching_commands_select_moments_once_in_order(self):
        cases = [
            ("python3 -I tools/agents/foreman.py --step x",
             ["before-dispatch"]),
            ("python3 -W ignore tools/agents/foreman.py", ["before-dispatch"]),
            ("python3 -X dev tools/agents/foreman.py", ["before-dispatch"]),
            ("python3 -Wignore tools/agents/foreman.py", ["before-dispatch"]),
            ("python3 --check-hash-based-pycs always tools/agents/foreman.py",
             ["before-dispatch"]),
            ("python3 -- tools/agents/foreman.py", ["before-dispatch"]),
            ("python3 -W ignore tools/agents/merge_lane.py", ["before-merge"]),
            ("python3 tools/agents/foreman.py --prompt -m",
             ["before-dispatch"]),
            ("tools/agents/merge_lane --lane 1", ["before-merge"]),
            ("python3 tools/agents/merge_lane.py", ["before-merge"]),
            ("sudo kill -TERM 123", ["before-stop"]),
            ("pkill -x foreman", ["before-stop"]),
            ("opencode run --session ses_x hello", ["before-dispatch"]),
            ("opencode run --session=ses_x hello", ["before-dispatch"]),
            ("kill 123 && kill 456 && tools/agents/merge_lane",
             ["before-stop", "before-merge"]),
            ("echo tools/agents/foreman.py kill", []),
            ("python3 other/foreman.py", []),
            ("python3 -c 'tools/agents/foreman.py'", []),
            ("python3 -m tools/agents/foreman.py", []),
            ("python3 -W ignore -c 'tools/agents/foreman.py'", []),
            ("python3 -ctools/agents/foreman.py", []),
            ("python3 -mtools/agents/foreman.py", []),
            ("python3 another.py tools/agents/foreman.py", []),
            ("python3 -W", []),
            ("python3 --", []),
            ("echo kill --session x", []),
            ("python3 -I /repo/tools/agents/foreman.py", ["before-dispatch"]),
            ("python3 nottools/agents/foreman.py", []),
            ("merge_lane --lane 1", ["before-merge"]),
            ("opencode run hello", []),
            ("opencode export --session x", []),
            ("echo 'kill", []),
        ]
        for command, expected in cases:
            with self.subTest(command=command):
                self.assertEqual(bash_guard.checklist_moments(hook(command)),
                                 expected)
        self.assertEqual(bash_guard.checklist_moments(
            hook("kill 1", tool="Edit")), [])
        self.assertEqual(bash_guard.checklist_moments(
            {"tool_name": "Bash"}), [])

    def test_context_is_json_on_stdout_without_a_permission_decision(self):
        output = io.StringIO()
        err = io.StringIO()
        data = hook("kill 123")
        code = bash_guard.main(io.StringIO(json.dumps(data)),
                               err, {}, stdout=output)
        self.assertEqual(code, 0)
        self.assertEqual(err.getvalue(), "")
        self.assertEqual(json.loads(output.getvalue()), {"hookSpecificOutput": {
            "hookEventName": "PreToolUse",
            "additionalContext": bash_guard.checklist_context(data)}})

    def test_real_section_is_shown_not_the_whole_file(self):
        context = bash_guard.checklist_context(hook("kill 123"))
        self.assertIn("before-stop", context)
        self.assertIn("PIDs", context)
        self.assertNotIn("Did the foreman's history check pass?", context)

    def test_dispatch_and_merge_show_their_actual_questions(self):
        context = bash_guard.checklist_context(hook(
            "python3 tools/agents/foreman.py && tools/agents/merge_lane.py"))
        self.assertIn("Is the lane's working tree clean?", context)
        self.assertIn("Did the foreman's history check pass?", context)
        self.assertNotIn("Are the target PIDs individually verified?", context)

    def test_no_context_and_missing_checklist_are_nonblocking(self):
        self.assertEqual(bash_guard.checklist_context(hook("echo hi")), "")
        with tempfile.TemporaryDirectory() as root:
            self.assertIn("checklist-orchestrator.md",
                          bash_guard.checklist_context(hook("kill 123"), root))

    def test_an_existing_refusal_still_blocks_without_context_json(self):
        output = io.StringIO()
        err = io.StringIO()
        code = bash_guard.main(io.StringIO(json.dumps(hook("pkill -f bazel"))),
                               err, {}, stdout=output)
        self.assertEqual(code, 2)
        self.assertEqual(output.getvalue(), "")
        self.assertIn(PKILL, err.getvalue())

    def test_missing_section_still_gives_a_nonblocking_reminder(self):
        with tempfile.TemporaryDirectory() as root:
            path = os.path.join(root, bash_guard.CHECKLIST_PATH)
            os.makedirs(os.path.dirname(path))
            with open(path, "w", encoding="utf-8") as f:
                f.write("# No sections\n")
            self.assertIn("Section unavailable",
                          bash_guard.checklist_context(hook("kill 123"), root))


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

    def test_every_rule_has_a_line_in_the_process_index(self):
        index = self.read("docs", "rules", "index-process.md")
        for rule, path in bash_guard.RULE_FILE.items():
            with self.subTest(rule=rule):
                self.assertIn("(/%s)" % path, index)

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


class EntryPointTest(unittest.TestCase):
    """The program settings.json runs, `python3 -I bash_guard.py`."""

    def run_program(self, stdin):
        script = os.path.join(
            os.path.dirname(os.path.abspath(bash_guard.__file__)),
            "bash_guard.py")
        return subprocess.run([sys.executable, "-I", script], input=stdin,
                              capture_output=True, text=True, check=False,
                              env={"HOME": HOME}, timeout=60)

    def test_deeply_nested_input_exits_2_not_with_a_traceback(self):
        done = self.run_program("[" * 100000)
        self.assertEqual(done.returncode, 2)
        self.assertNotIn("Traceback", done.stderr)


def main():
    rest = []
    for arg in sys.argv[1:]:
        if arg.startswith("anchor="):
            REAL["root"] = os.path.dirname(
                os.path.realpath(arg[len("anchor="):]))
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
