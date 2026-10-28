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
ALL_RULES = [PKILL, MAIN_CHECKOUT, RUN_FAST, RESET_HARD, PIPE_BAZEL, ADMISSION]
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

    def setUp(self):
        self.enterContext(mock.patch.dict(os.environ, DCFS_BAZEL_GATE="1"))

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


class SwitchTest(unittest.TestCase):

    def test_disabled_allows_bare_and_wrapped_bazel(self):
        for value in (None, "0"):
            with mock.patch.dict(os.environ, {}, clear=True):
                if value is not None:
                    os.environ["DCFS_BAZEL_GATE"] = value
                for prefix in ("bazel ", GATE + "bazel "):
                    self.assertEqual(decide(prefix + "test //tools/..."), [])
                self.assertEqual(rules(decide("bazel run --config=fast //x")),
                                 [RUN_FAST])
                self.assertEqual(rules(decide("bazel test //x", cwd=MAIN)),
                                 [MAIN_CHECKOUT])
                self.assertEqual(rules(decide("bazel test //x | tail && ls")),
                                 [PIPE_BAZEL])

    def test_enabled_requires_gate(self):
        with mock.patch.dict(os.environ, DCFS_BAZEL_GATE="1"):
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

    def test_input_without_a_command_is_allowed(self):
        self.assertEqual(bash_guard.decide({"tool_name": "Bash"}, LANE, HOME,
                                           lambda path: True), [])
        self.assertEqual(bash_guard.decide({"tool_name": "Bash",
                                            "tool_input": {"command": 3}},
                                           LANE, HOME, lambda path: True), [])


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


class RuleSummaryTest(unittest.TestCase):

    def test_every_rule_has_a_summary_for_the_workers_instructions(self):
        # foreman.py gives the summaries to every worker (F235).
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

    def test_malformed_input_exits_0_with_one_line(self):
        for text in ("", "not json", "[1]", "null"):
            with self.subTest(text=text):
                code, err = self.run_main(text)
                self.assertEqual(code, 0)
                self.assertLessEqual(len(err.splitlines()), 1)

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

    def test_settings_register_the_hook_on_bash(self):
        settings = json.loads(self.read(".claude", "settings.json"))
        groups = settings["hooks"]["PreToolUse"]
        commands = [h["command"] for g in groups if g["matcher"] == "Bash"
                    for h in g["hooks"]]
        self.assertTrue([c for c in commands if "bash_guard.py" in c])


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
