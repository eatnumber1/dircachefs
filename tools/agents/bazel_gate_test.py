# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Weighted, crash-safe Bazel admission tests."""

import concurrent.futures
import contextlib
import fcntl
import importlib
import io
import json
import os
import pathlib
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import unittest
from unittest import mock

# Isolated host runs exclude adjacent modules, as in bash_guard.py.
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import bash_guard  # noqa: E402
import test_shards  # noqa: E402


WRAPPER = "python3 -I tools/agents/bazel_gate.py "


class GuardTest(unittest.TestCase):

    def decide(self, command):
        return bash_guard.decide(
            {"tool_name": "Bash", "tool_input": {"command": command},
             "cwd": "/repo/lanes/lane-1"},
            "/repo/lanes/lane-1", "/home/test", lambda path: False)

    def test_heavy_bazel_requires_the_named_wrapper(self):
        for verb in ("build", "test", "run", "coverage"):
            for executable in ("bazel", "/usr/bin/bazelisk"):
                with self.subTest(verb=verb, executable=executable):
                    got = self.decide(executable + " --output_base=/x " +
                                      verb + " //tools/...")
                    self.assertTrue(got)
                    self.assertIn("tools/agents/bazel_gate.py", got[0].message)

    def test_queries_and_wrapped_commands_pass(self):
        verbs = ("query", "cquery", "aquery", "info", "shutdown", "version")
        for verb in verbs:
            self.assertEqual(self.decide("bazel " + verb), [])
        self.assertEqual(self.decide(WRAPPER + "test //tools/..."), [])
        self.assertEqual(self.decide(WRAPPER + "bazel test //tools/..."), [])

    def test_a_mention_does_not_authorize_an_unwrapped_command(self):
        self.assertTrue(self.decide("echo '" + WRAPPER +
                                    "'; bazel test //tools/..."))

    def test_split_startup_option_cannot_hide_a_heavy_command(self):
        self.assertTrue(self.decide("bazel --output_base /x test //tools/..."))

    def test_jvm_profile_startup_value_cannot_hide_heavy_commands(self):
        self.assertTrue(self.decide(
            "bazel --host_jvm_profile /x test //dcfs:y"))
        self.assertTrue(self.decide(
            "bazel --host_jvm_profile /x query //dcfs:y"))
        self.assertEqual(self.decide(
            "bazel --host_jvm_profile=/x query //dcfs:y"), [])

    def test_unknown_commands_require_admission(self):
        self.assertTrue(self.decide("bazel future-command //dcfs:y"))

    def test_unknown_startup_value_cannot_impersonate_a_free_command(self):
        for value in ("query", "info", "version", "build"):
            with self.subTest(value=value):
                self.assertTrue(self.decide(
                    "bazel --unlisted_opt " + value + " test //dcfs:y"))

    def test_wrapping_does_not_bypass_existing_guards(self):
        self.assertTrue(self.decide(WRAPPER + "run --config=fast //tools:x"))
        self.assertTrue(self.decide(WRAPPER + "test //x | tail && git commit"))

    def test_ambiguous_startup_still_names_the_run_fast_rule(self):
        for startup in ("--output_base /x", "--unlisted_opt query"):
            for config in ("--config=fast", "--config fast"):
                with self.subTest(startup=startup, config=config):
                    command = "bazel %s run %s //x" % (startup, config)
                    rules = {r.rule for r in self.decide(command)}
                    self.assertIn("rule-parallelism-and-budget", rules)
                    self.assertIn("rule-no-bazel-run-fast", rules)
                    wrapped = {r.rule for r in self.decide(WRAPPER + command)}
                    self.assertIn("rule-no-bazel-run-fast", wrapped)

    def test_ambiguous_startup_ignores_run_fast_after_program_boundary(self):
        for suffix in ("run //x -- --config=fast",
                       "test //x -- run --config=fast"):
            with self.subTest(suffix=suffix):
                rules = {r.rule for r in self.decide(
                    "bazel --output_base /x " + suffix)}
                self.assertNotIn("rule-no-bazel-run-fast", rules)


class SpaceRefusalTest(unittest.TestCase):
    """F1109: a heavy command is refused while the output base's filesystem
    is short of space or inodes (russ, 2026-11-18: the disk of
    ~/.cache/bazel filled and every run failed with ENOSPC)."""

    def setUp(self):
        self.gate = importlib.import_module("bazel_gate")

    @staticmethod
    def stat(free_gib, inode_percent):
        total_inodes = 1000
        return mock.Mock(
            f_frsize=4096, f_bavail=free_gib * 2**30 // 4096,
            f_files=total_inodes, f_favail=total_inodes * inode_percent // 100)

    def refusal(self, free_gib, inode_percent):
        with mock.patch.object(
                self.gate.os, "statvfs",
                return_value=self.stat(free_gib, inode_percent)), \
                mock.patch.object(self.gate, "backing_file",
                                  return_value=None):
            return self.gate.space_refusal("/out")

    def test_enough_space_and_inodes_pass(self):
        self.assertIsNone(self.refusal(40, 30))

    def test_the_bound_is_the_measured_cold_lane_cost_times_1_5(self):
        # A cold lane costs 9.1 GiB (external 2.8, bazel-out 6.3; F1109).
        self.assertEqual(self.gate.MIN_FREE_BYTES, 14 * 2**30)
        self.assertIsNone(self.refusal(14, 30))
        self.assertIn("free space", self.refusal(13, 30))
        # The refusal says what to do and names its rule.
        self.assertTrue(self.refusal(13, 30).endswith(self.gate.SPACE_FIX))
        self.assertIn("docs/rules/process/bazel-output-bases.md",
                      self.gate.SPACE_FIX)

    def test_short_inodes_are_refused_and_named(self):
        message = self.refusal(40, 4)
        self.assertIn("inodes", message)
        self.assertNotIn("free space", message)
        self.assertTrue(message.endswith(self.gate.SPACE_FIX))
        self.assertIsNone(self.refusal(40, 5))

    def test_backing_file_is_read_from_the_loop_device_of_the_path(self):
        with tempfile.TemporaryDirectory() as root:
            sysfs = pathlib.Path(root)
            loop = sysfs / "devices" / "virtual" / "block" / "loop7"
            (loop / "loop").mkdir(parents=True)
            (loop / "loop" / "backing_file").write_text("/img/x.img\n")
            (sysfs / "dev" / "block").mkdir(parents=True)
            os.symlink(loop, sysfs / "dev" / "block" / "7:0")
            (sysfs / "block").mkdir()
            os.symlink(loop, sysfs / "block" / "loop7")
            fake = mock.Mock(st_dev=os.makedev(7, 0))
            with mock.patch.object(self.gate.os, "stat", return_value=fake):
                self.assertEqual(
                    self.gate.backing_file("/out", sys_root=str(sysfs)),
                    "/img/x.img")
            plain = mock.Mock(st_dev=os.makedev(8, 1))
            with mock.patch.object(self.gate.os, "stat", return_value=plain):
                self.assertIsNone(
                    self.gate.backing_file("/out", sys_root=str(sysfs)))

    def test_the_filesystem_of_the_backing_file_is_checked_and_named(self):
        def statvfs(path):
            return self.stat(40 if path == "/out" else 3, 30)
        with mock.patch.object(self.gate.os, "statvfs", statvfs), \
                mock.patch.object(self.gate, "backing_file",
                                  return_value="/home/x/disk.img"):
            message = self.gate.space_refusal("/out")
        self.assertIn("/home/x", message)
        self.assertIn("backing", message)
        self.assertIn("free space", message)

    def test_a_plain_disk_skips_the_second_check(self):
        with mock.patch.object(self.gate.os, "statvfs",
                               return_value=self.stat(40, 30)), \
                mock.patch.object(self.gate, "backing_file",
                                  return_value=None):
            self.assertIsNone(self.gate.space_refusal("/out"))

    def test_the_loop_fs_alone_short_is_named_as_itself(self):
        def statvfs(path):
            return self.stat(3 if path == "/out" else 40, 30)
        with mock.patch.object(self.gate.os, "statvfs", statvfs), \
                mock.patch.object(self.gate, "backing_file",
                                  return_value="/home/x/disk.img"):
            message = self.gate.space_refusal("/out")
        self.assertIn("/out", message)
        self.assertNotIn("backing", message)

    def test_a_heavy_command_is_refused_before_admission(self):
        out = io.StringIO()
        with mock.patch.object(
                self.gate, "space_refusal", return_value="short of space"), \
                mock.patch.object(self.gate, "reserve") as reserve, \
                contextlib.redirect_stderr(out):
            self.assertEqual(self.gate.main(["bazel", "test", "//..."]), 1)
        reserve.assert_not_called()
        self.assertIn("short of space", out.getvalue())


class WeightTest(unittest.TestCase):

    def setUp(self):
        self.gate = importlib.import_module("bazel_gate")

    def test_non_heavy_commands_are_free(self):
        verbs = ("query", "cquery", "aquery", "info", "shutdown", "version",
                 "help", "license")
        for verb in verbs:
            self.assertEqual(self.gate.weight([verb, "//..."]), 0)

    def test_commands_that_start_no_build_workers_are_free(self):
        # `bazel help` of 9.2.0 lists 20 commands. These six run no action:
        # clean deletes output ("Removes bazel-created output ... and bazel
        # metadata"), dump prints the server's state, canonicalize-flags
        # parses options, mod prints the module graph, fetch and vendor load
        # packages and download repositories (as query does, which is free).
        # A `clean --expunge` waited 39 minutes for two units on 2026-10-31.
        for verb in ("clean", "dump", "canonicalize-flags", "mod", "fetch",
                     "vendor"):
            for args in ([verb], [verb, "--expunge"], [verb, "//..."],
                         ["--output_base=/x", verb]):
                with self.subTest(args=args):
                    self.assertEqual(self.gate.weight(args), 0)

    def test_commands_that_build_cost_a_claim_by_name(self):
        # They compile (mobile-install, print_action) as build does, and
        # a command Bazel adds later is unknown: both stay FULL.
        for verb in ("mobile-install", "print_action", "future-command"):
            with self.subTest(verb=verb):
                self.assertEqual(self.gate.weight([verb, "//tools/..."]),
                                 self.gate.FULL)

    def test_unknown_commands_cost_full_weight(self):
        for args in (["future-command", "//tools/..."],
                     ["--future_option", "/x", "test", "//dcfs:y"], []):
            self.assertEqual(self.gate.weight(args), 2)

    def test_unknown_startup_values_cost_full_weight(self):
        for value in (*self.gate.UNMETERED, "build", "--batch"):
            with self.subTest(value=value):
                args = ["--unlisted_opt", value, "test", "//dcfs:y"]
                self.assertEqual(self.gate.weight(args), self.gate.FULL)

    def test_jvm_profile_value_is_not_the_subcommand(self):
        args = ["--host_jvm_profile", "/x", "test", "//dcfs:y"]
        self.assertEqual(self.gate.command_parts(args), (None, []))
        self.assertEqual(self.gate.weight(args), 2)
        with self.assertRaisesRegex(ValueError, "use --name=value"):
            self.gate.client_args(args, 2)

    def test_startup_value_matching_command_keeps_its_position(self):
        args = ["--host_jvm_profile=test", "test", "//dcfs:y"]
        self.assertEqual(self.gate.client_args(args, 2)[:3],
                         ["--host_jvm_profile=test", "test", "//dcfs:y"])

    def test_self_contained_startup_options_keep_boundaries(self):
        for option in ("--host_jvm_profile", "--output_base", "--unlisted_opt"):
            for value in ("/x", "query", "test", "--nobatch"):
                startup = [option + "=" + value]
                with self.subTest(startup=startup):
                    self.assertEqual(self.gate.command_parts(
                        [*startup, "test", "//dcfs:y"]),
                                     ("test", ["//dcfs:y"]))
                    self.assertEqual(self.gate.weight(
                        [*startup, "test", "//dcfs:y"]), 2)
                    self.assertEqual(self.gate.weight(
                        [*startup, "query", "//dcfs:y"]), 0)

    def test_empty_client_arguments_get_only_resource_caps(self):
        self.assertEqual(self.gate.client_args([], 2)[0], "--jobs=4")

    def test_host_targets_and_builds_are_light(self):
        for args in (["test", "--config=fast", "//tools/agents/..."],
                     ["test", "//tools/agents:bazel_gate_test"],
                     ["build", "//dcfs:dcfs"],
                     ["run", "//tools:repo_shape", "--", "//test/qemu/..."]):
            actual = self.gate.weight(args, guest_check=lambda _: False)
            self.assertEqual(actual, 1)

    def test_fast_tools_wildcard_is_light_without_a_guest_query(self):
        def unexpected_query(targets):
            self.fail("fast tools selection must not query guest metadata")

        for config in (["--config=fast"], ["--config", "fast"]):
            self.assertEqual(self.gate.weight(
                ["test", *config, "//tools/..."],
                guest_check=unexpected_query), 1)

    def test_non_fast_tools_wildcard_checks_for_guests(self):
        self.assertEqual(self.gate.weight(
            ["test", "//tools/..."],
            guest_check=lambda targets: True), 2)
        self.assertEqual(self.gate.weight(
            ["test", "--test_arg", "--config=fast", "//tools/..."],
            guest_check=lambda targets: True), 2)

    def test_fast_tools_exception_keeps_mixed_guest_selections_full(self):
        for target in ("//dcfs:syscalls_test", "//formal:identity_test",
                       "//test/qemu/...", "//tools:test_first_test"):
            self.assertEqual(self.gate.weight(
                ["test", "--config=fast", "//tools/...", target],
                guest_check=lambda targets: True), 2)

    def test_parent_segments_are_full_before_any_tools_light_exception(self):
        def unexpected_query(targets):
            self.fail("parent segments must be full without a guest query")

        for target in ("//tools/agents/../../dcfs:x", "//tools/../dcfs:x"):
            for prefix in (["test"], ["test", "--config=fast"]):
                for targets in ([target], ["//tools/...", target]):
                    with self.subTest(prefix=prefix, targets=targets):
                        self.assertEqual(self.gate.weight(
                            [*prefix, *targets], guest_check=unexpected_query),
                                         self.gate.FULL)

    def test_bare_startup_options_are_ambiguous_even_without_a_value(self):
        for option in ("--client_debug", "--unlisted_opt", "--"):
            with self.subTest(option=option):
                self.assertIsNone(self.gate.startup_end([option, "query"]))
                self.assertEqual(self.gate.weight([option, "query"]), 2)
                with self.assertRaisesRegex(ValueError, "ambiguous startup"):
                    self.gate.client_args([option, "query"], 2)

    def test_heavy_client_preserves_explicit_server_mode(self):
        args = ["--nobatch", "build", "//tools/agents:bazel_gate_lib"]
        capped = self.gate.client_args(args, 1)
        self.assertEqual(capped[:3], args)
        self.assertNotIn("--batch", capped)
        self.assertEqual(self.gate.client_args(["query", "//..."], 0),
                         ["query", "//..."])

    def test_query_is_unconfigured_bounded_and_failure_is_conservative(self):
        calls = []

        def run(argv, **kwargs):
            calls.append(argv)
            return subprocess.CompletedProcess(argv, 1, "", "query failed")

        self.assertTrue(self.gate.tools_have_guests(
            "bazel", ["--output_base=/x"], ["//tools/..."], run=run))
        self.assertEqual(len(calls), 1)
        self.assertEqual(calls[0][:3], ["bazel", "--output_base=/x", "query"])
        self.assertNotIn("deps(", calls[0][-1])
        self.assertIn('tests(set("//tools/..."))', calls[0][-1])

    def test_query_handles_guest_and_host_results(self):
        for stdout, expected in (("", False), ("//tools:guest_test\n", True)):
            def run(argv, **kwargs):
                return subprocess.CompletedProcess(argv, 0, stdout, "")

            self.assertEqual(self.gate.tools_have_guests(
                "bazel", [], ["//tools:some_test"], run=run), expected)

    def test_guests_mixed_relative_and_unknown_targets_are_full_weight(self):
        for target in ("//test/qemu/...", "//dcfs:syscalls_test",
                       "//formal:identity_test", "//...", ":local_test",
                       "@other//tools:check"):
            self.assertEqual(self.gate.weight(["test", target]), 2)
            self.assertEqual(self.gate.weight(
                ["coverage", "//tools/...", target]), 2)
        self.assertEqual(self.gate.weight(
            ["test", "--target_pattern_file=x"]), 2)
        self.assertEqual(self.gate.weight(["test"]), 2)

    def test_startup_options_and_split_option_values(self):
        self.assertEqual(self.gate.weight(
            ["--output_base=/x", "test", "--config", "fast",
             "//tools/agents/..."]), 1)
        self.assertEqual(self.gate.weight(
            ["--output_base", "/x", "test", "--config", "fast",
             "//tools/agents/..."]), 2)
        self.assertEqual(self.gate.weight(
            ["test", "--test_arg", "//tools/...", "//dcfs:x_test"]), 2)

    def test_caps_cannot_be_overridden_and_run_arguments_are_preserved(self):
        args = ["run", "--jobs=99", "//tools:x", "--", "--jobs=100"]
        capped = self.gate.capped_args(args, 1)
        self.assertEqual(capped[-2:], ["--", "--jobs=100"])
        self.assertIn("--jobs=2", capped[:-2])
        self.assertIn("--local_resources=cpu=2", capped[:-2])
        self.assertIn("--local_test_jobs=2", capped[:-2])
        self.assertIn("--jobs=4", self.gate.capped_args(["test", "//..."], 2))


class RemoteWeightTest(unittest.TestCase):
    """A `--config=remote` invocation compiles and runs most tests on
    BuildBuddy. One with no local test reserves nothing and keeps a cap of
    two CPUs; one with local tests reserves a full slot, capped at four
    CPUs and two test jobs. --jobs is left alone, because it bounds the
    remote actions too."""

    def setUp(self):
        self.gate = importlib.import_module("bazel_gate")

    def flags(self, args, units):
        # What the gate added, where it put it: the caps, by multiset
        # difference, because a run's come before its `--`.
        added = self.gate.capped_args(args, units)
        for flag in args:
            added.remove(flag)
        return added

    def cpu_cap(self, args, units):
        caps = [int(flag.split("=")[-1]) for flag in self.flags(args, units)
                if flag.startswith("--local_resources=cpu=")]
        self.assertEqual(len(caps), 1)
        return caps[0]

    def test_a_remote_heavy_invocation_reserves_a_full_slot(self):
        for command in ("build", "test", "coverage"):
            for remote in (["--config=remote"], ["--config", "remote"]):
                args = [command, *remote, "//dcfs:x", "//test/qemu/..."]
                self.assertEqual(self.gate.weight(args), 2, args)
        self.assertEqual(self.gate.weight(
            ["--output_base=/x", "test", "--config=remote", "//formal:y"]), 2)

    def test_a_remote_run_weighs_what_it_did_before(self):
        # The program of a run executes outside Bazel's resource manager,
        # so no cpu cap bounds it: --config=remote earns no discount.
        for args, units in (
                (["run", "--config=remote", "//test/qemu:x"], 2),
                (["run", "--config", "remote", "//dcfs:x"], 2),
                (["run", "--config=remote", "//tools/agents:x"], 1),
                (["run", "--config=remote", "//tools:x", "--", "a"], 2)):
            self.assertEqual(self.gate.weight(
                args, guest_check=lambda _: True), units, args)
            self.assertTrue(any(flag.startswith("--jobs=")
                                for flag in self.flags(args, units)), args)
        self.assertEqual(self.gate.weight(
            ["run", "--config=remote", "//tools:x"],
            guest_check=lambda _: False), 1)

    def test_a_remote_run_that_only_builds_reserves_nothing(self):
        # A run with its own --script_path runs no program: it is a remote
        # build of the tool (tools/history_gate.sh builds its three so).
        asked = []

        def local(targets):
            asked.append(targets)
            return False
        for script in (["--script_path=/tmp/s"], ["--script_path", "/tmp/s"]):
            args = ["run", "--config=remote", *script, "//tools:weakens_tool"]
            self.assertEqual(
                self.gate.weight(args, guest_check=lambda _: True,
                                 local_check=local), 0, args)
        self.assertEqual(asked, [["//tools:weakens_tool"]] * 2)
        # Not remote, or with a flag that can move execution: as before.
        self.assertEqual(self.gate.weight(
            ["run", "--script_path=/tmp/s", "//tools:weakens_tool"],
            guest_check=lambda _: False, local_check=local), 1)
        self.assertEqual(self.gate.weight(
            ["run", "--config=remote", "--script_path=/tmp/s",
             "--spawn_strategy=local", "//tools:weakens_tool"],
            guest_check=lambda _: False, local_check=local), 2)

    def test_a_remote_selection_with_no_local_test_reserves_nothing(self):
        asked = []

        def local(targets):
            asked.append(targets)
            return False
        for command in ("build", "test", "coverage"):
            self.assertEqual(self.gate.weight(
                [command, "--config=remote", "--config=fast", "//tools/...",
                 "--", "-//tools:x"], local_check=local), 0, command)
        self.assertEqual(asked, [["//tools/..."]] * 3)

    def test_a_flag_that_can_move_execution_reserves_a_full_slot(self):
        for flag in (["--remote_executor="], ["--noremote_executor"],
                     ["--spawn_strategy=local"], ["--strategy=X=local"],
                     ["--strategy", "local"], ["--config=local"],
                     ["--config", "other"], ["--jobs=64"],
                     ["--remote_executor=", "--keep_going"]):
            self.assertEqual(self.gate.weight(
                ["test", "--config=remote", *flag, "//dcfs/..."],
                local_check=lambda targets: False), 2, flag)

    def test_a_flag_off_the_deny_list_leaves_a_remote_selection_free(self):
        # russ, 2026-12-14: "Invert to a deny list": a flag nobody listed
        # reserves nothing unless it can move execution here.
        for flag in (["--ui_event_filters=-info"], ["--build_event_json_file",
                     "/tmp/b.json"], ["--verbose_failures"],
                     ["--noremote_accept_cached"], ["--explain=/tmp/e"]):
            self.assertEqual(self.gate.weight(
                ["test", "--config=remote", *flag, "//dcfs/..."],
                local_check=lambda targets: False), 0, flag)

    def test_every_flag_of_the_deny_list_reserves_a_full_slot(self):
        for flag in (["--strategy_regexp=X=local"], ["--genrule_strategy=local"],
                     ["--test_strategy=exclusive"], ["--local_cpu_resources=8"],
                     ["--local_test_jobs", "4"], ["--remote_local_fallback"],
                     ["--remote_local_fallback_strategy=local"],
                     ["--modify_execution_info=.*=+no-remote"],
                     ["--dynamic_local_strategy=local"],
                     ["--internal_spawn_scheduler"], ["--worker_max_instances=4"],
                     ["-j", "8"]):
            self.assertEqual(self.gate.weight(
                ["test", "--config=remote", *flag, "//dcfs/..."],
                local_check=lambda targets: False), 2, flag)

    def test_the_flags_agents_pass_leave_a_remote_selection_free(self):
        # What tools/history_gate.sh and test_first pass, and the flags that
        # only filter or report.
        flags = ["--config=fast", "--keep_going", "-k", "--test_output=errors",
                 "--test_output", "all", "--color=no", "--curses=no",
                 "--noshow_progress", "--test_filter=A.b",
                 "--test_filter", "A.b", "--test_tag_filters=-x",
                 "--test_size_filters=small", "--build_tests_only",
                 "--nocache_test_results", "--test_arg=--remote_executor=",
                 "--test_arg", "--spawn_strategy=local", "--test_env=A=b",
                 "--remote_download_regex=.*/test[.]xml$",
                 "--test_summary=short", "--test_summary", "terse"]
        for command in ("build", "test", "coverage"):
            for lead in (["--config=remote"], ["--config", "remote"]):
                self.assertEqual(self.gate.weight(
                    [command, *lead, *flags, "//dcfs/...", "--",
                     "-//dcfs:x", "--remote_executor="],
                    local_check=lambda targets: False), 0, command)

    def test_a_remote_pattern_file_is_read_for_its_targets(self):
        # 2026-12-12: a remote run of a list of tests held a full slot for
        # 22 minutes because the gate did not read the list.
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        path = pathlib.Path(tmp.name) / "targets"
        path.write_text("# a list\n//dcfs:a_test\n\n -//dcfs:b_test\n"
                        "//test/qemu:c_test\n", encoding="utf-8")
        asked = []

        def check(targets):
            asked.append(targets)
            return False

        self.assertEqual(self.gate.weight(
            ["test", "--config=remote", "--keep_going",
             "--target_pattern_file=%s" % path, "//tools:d_test"],
            local_check=check), 0)
        self.assertEqual(
            asked, [["//dcfs:a_test", "//test/qemu:c_test", "//tools:d_test"]])
        # A local test in the file still reserves a full slot.
        self.assertEqual(self.gate.weight(
            ["test", "--config=remote", "--target_pattern_file=%s" % path],
            local_check=lambda targets: True), 2)

    def test_repeated_and_presubmit_remote_runs_reserve_nothing(self):
        # What a batch of repeated runs passes (2026-12-12: such a batch
        # held half the machine for an hour while it ran on the executors).
        self.assertEqual(self.gate.weight(
            ["coverage", "--config=remote", "--config=presubmit",
             "--nocache_test_results", "--runs_per_test=60",
             "--test_output=errors", "--profile=/tmp/p.gz", "//test/qemu:x"],
            local_check=lambda targets: False), 0)

    def test_a_run_that_filters_out_local_tests_is_asked_about_the_rest(self):
        asked = []

        def unfiltered(targets):
            asked.append("unfiltered")
            return True

        def filtered(targets):
            asked.append("filtered")
            return False

        for command in ("test", "coverage"):
            for flag in (["--test_tag_filters=-no-remote-exec"],
                         ["--test_tag_filters", "-x,-no-remote-exec"],
                         ["--test_tag_filters=x",
                          "--test_tag_filters=-no-remote-exec"]):
                self.assertEqual(self.gate.weight(
                    [command, "--config=remote", *flag, "--", "//tools/..."],
                    local_check=unfiltered, filtered_check=filtered), 0, flag)
        self.assertEqual(asked, ["filtered"] * 6)
        # A filter that keeps the local tests, a later one that drops the
        # exclusion, and a build (which no test filter narrows) are asked
        # about the whole selection.
        for argv in (["test", "--config=remote", "--test_tag_filters=-x",
                      "//tools/..."],
                     ["test", "--config=remote",
                      "--test_tag_filters=-no-remote-exec",
                      "--test_tag_filters=x", "//tools/..."],
                     ["test", "--config=remote",
                      "--test_tag_filters=no-remote-exec", "//tools/..."],
                     ["build", "--config=remote",
                      "--test_tag_filters=-no-remote-exec", "//tools/..."]):
            self.assertEqual(self.gate.weight(
                argv, local_check=unfiltered, filtered_check=filtered),
                2, argv)

    def test_the_filtered_query_drops_only_no_remote_exec_tests(self):
        seen = []

        def run(command, **kwargs):
            seen.append(command[-1])
            return subprocess.CompletedProcess(command, 0, stdout="", stderr="")

        self.assertFalse(self.gate.selection_runs_locally(
            "bazel", [], ["//tools/..."], run=run, filtered=True))
        self.assertIn("except attr(tags,", seen[0])
        self.assertIn("no-remote-exec", seen[0].split("except")[1])
        self.assertNotIn("exclusive", seen[0].split("except")[1])
        self.assertTrue(seen[0].startswith("let selected = tests(set("))

    def test_a_remote_selection_with_a_local_test_reserves_a_full_slot(self):
        for command in ("build", "test", "coverage"):
            self.assertEqual(self.gate.weight(
                [command, "--config=remote", "//test/qemu/..."],
                local_check=lambda targets: True), 2, command)

    def test_a_remote_selection_that_cannot_be_read_reserves_a_full_slot(self):
        def unexpected(targets):
            self.fail("nothing to ask about")
        for args in (["test", "--config=remote"],
                     ["test", "--config=remote", "--target_pattern_file=f"],
                     ["test", "--config=remote", "--", "-//x:y"]):
            self.assertEqual(self.gate.weight(
                args, local_check=unexpected), 2, args)

    def test_a_local_invocation_does_not_ask_the_local_query(self):
        def unexpected(targets):
            self.fail("only a remote selection is asked")
        self.assertEqual(self.gate.weight(
            ["test", "//dcfs/..."], local_check=unexpected), 2)
        self.assertEqual(self.gate.weight(
            ["build", "//dcfs:dcfs"], local_check=unexpected), 1)

    def test_a_failed_local_query_says_local(self):
        calls = []

        def run(argv, **kwargs):
            calls.append(argv)
            return subprocess.CompletedProcess(argv, 1, "", "query failed")

        self.assertTrue(self.gate.selection_runs_locally(
            "bazel", ["--output_base=/x"], ["//tools/..."], run=run))
        self.assertEqual(calls[0][:3], ["bazel", "--output_base=/x", "query"])
        self.assertNotIn("deps(", calls[0][-1])
        self.assertIn('tests($selected) + $selected', calls[0][-1])

    def test_the_local_query_reads_the_result(self):
        for stdout, expected in (("", False), ("//tools:t\n", True)):
            def run(argv, **kwargs):
                return subprocess.CompletedProcess(argv, 0, stdout, "")
            self.assertEqual(self.gate.selection_runs_locally(
                "bazel", [], ["//tools:t"], run=run), expected)

    def test_the_local_tags_match_what_keeps_work_off_executors(self):
        import re
        for tags in ("[no-remote-exec]", "[e2e, no-sandbox, no-remote-exec, "
                     "cpu:2]", "[no-remote]", "[local]", "[a, local, b]",
                     "[exclusive]"):
            self.assertTrue(re.search(self.gate.LOCAL_TAGS, tags), tags)
        for tags in ("[]", "[e2e, cpu:2, no-sandbox]", "[localhost]",
                     "[not-local]", "[cpu:local]", "[exclusive-if-local]"):
            self.assertFalse(re.search(self.gate.LOCAL_TAGS, tags), tags)

    def test_an_unmetered_remote_selection_keeps_the_local_caps(self):
        for command in ("build", "test", "coverage"):
            argv = [command, "--config=remote", "--local_test_jobs=9",
                    "--local_resources=cpu=9", "//tools/..."]
            self.assertEqual(self.gate.client_args(argv, 0)[len(argv):],
                             ["--local_resources=cpu=2",
                              "--local_test_jobs=2"])
        # A run that only builds is a remote build here too: the caps of
        # one, and no --jobs cap on what the executors run.
        argv = ["run", "--config=remote", "--script_path=/tmp/s",
                "--local_test_jobs=9", "--local_resources=cpu=9", "//tools:x"]
        self.assertEqual(self.gate.client_args(argv, 0)[len(argv):],
                         ["--local_resources=cpu=2", "--local_test_jobs=2"])
        # A free command is passed on untouched.
        argv = ["query", "--config=remote", "//tools/..."]
        self.assertEqual(self.gate.client_args(argv, 0), argv)

    def test_a_remote_selection_is_not_queried_for_guests(self):
        def unexpected(targets):
            self.fail("a remote invocation must not run the guest query")
        self.assertEqual(self.gate.weight(
            ["test", "--config=remote", "//tools/..."],
            guest_check=unexpected), 2)

    def test_a_remote_invocation_gets_the_local_caps_and_no_jobs_cap(self):
        # A remote selection with local tests holds a full slot, so two
        # guests of two vCPUs each run at once, as in a local invocation.
        args = ["test", "--config=remote", "//dcfs/..."]
        self.assertEqual(self.flags(args, self.gate.weight(args)),
                         ["--local_resources=cpu=4", "--local_test_jobs=2"])

    def test_a_local_invocation_is_charged_and_capped_as_before(self):
        self.assertEqual(self.gate.weight(["test", "//dcfs/..."]), 2)
        self.assertEqual(self.flags(["test", "//dcfs/..."], 2), [
            "--jobs=4", "--local_resources=cpu=4", "--local_test_jobs=2"])
        self.assertEqual(self.gate.weight(["build", "//dcfs:dcfs"]), 1)
        self.assertEqual(self.flags(["build", "//dcfs:dcfs"], 1), [
            "--jobs=2", "--local_resources=cpu=2", "--local_test_jobs=2"])

    def test_remote_in_a_value_is_not_remote(self):
        for args in (["test", "--test_arg", "--config=remote", "//dcfs/..."],
                     ["test", "--test_arg=--config=remote", "//dcfs/..."],
                     ["run", "//dcfs:x", "--", "--config=remote"]):
            self.assertEqual(self.gate.weight(args), 2, args)
            self.assertTrue(any(flag.startswith("--jobs=")
                                for flag in self.flags(args, 2)), args)

    def test_a_remote_command_line_cannot_raise_the_local_caps(self):
        for raising in (["--local_resources=cpu=64"],
                        ["--local_resources=cpu=HOST_CPUS"],
                        ["--local_resources", "cpu=64"],
                        ["--local_test_jobs=64"],
                        ["--local_test_jobs=0"],
                        ["--local_test_jobs", "auto"],
                        ["--jobs=64", "--local_resources=cpu=8",
                         "--local_test_jobs=8"]):
            args = ["test", "--config=remote", *raising, "//dcfs/..."]
            # A flag that is not free makes the selection a metered one.
            units = self.gate.weight(args)
            self.assertEqual(self.gate.REMOTE, units, args)
            capped = self.flags(args, units)
            self.assertIn("--local_resources=cpu=4", capped, args)
            self.assertIn("--local_test_jobs=2", capped, args)
            # An unmetered selection's backstop cannot be raised either.
            self.assertIn("--local_resources=cpu=2", self.flags(args, 0),
                          args)
        # Lowering stays the caller's right.
        self.assertEqual(self.cpu_cap(
            ["test", "--config=remote", "--local_resources=cpu=1", "//x"], 1),
                         1)

    def test_the_caps_of_all_admitted_invocations_fit_the_host(self):
        # UNITS = 4 units of CPUS_PER_UNIT = 2 CPUs are the host's 8 cores.
        # A remote invocation with local tests reserves a full slot and its
        # cpu cap is that slot's four CPUs: two run at once and the CPUs
        # they may use are 2 * 4 = 8.
        args = ["test", "--config=remote", "//dcfs/..."]
        units = self.gate.weight(args)
        admitted = self.gate.UNITS // units
        self.assertEqual(admitted, 2)
        self.assertEqual(self.cpu_cap(args, units),
                         units * self.gate.CPUS_PER_UNIT)
        self.assertLessEqual(admitted * self.cpu_cap(args, units), 8)
        # Whatever mix fills the units: a cap never exceeds its units' CPUs.
        full = ["test", "//dcfs/..."]
        self.assertEqual(self.cpu_cap(full, 2), 2 * self.gate.CPUS_PER_UNIT)
        self.assertEqual(2 * self.cpu_cap(full, 2), 8)


class SlotsTest(unittest.TestCase):

    def setUp(self):
        self.gate = importlib.import_module("bazel_gate")
        # //formal:trace_gate_test sets this: the gate writes a line per step
        # of formal/gate.tla, one file per test (formal/README.md, "Trace
        # validation of the gate").
        trace_dir = os.environ.get("DCFS_BAZEL_GATE_TRACE_DIR")
        if trace_dir:
            self.enterContext(mock.patch.dict(os.environ, {
                self.gate.TRACE_ENV: str(
                    pathlib.Path(trace_dir) / (self.id() + ".jsonl"))}))
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.directory = pathlib.Path(tmp.name) / "slots"
        self.children = []
        self.addCleanup(self.reap)

    def reap(self):
        for child in self.children:
            if child.poll() is None:
                child.kill()
            child.wait()
            child.stdin.close()
            child.stdout.close()
            if child.stderr is not None:
                child.stderr.close()

    def start(self, units, join=False, exit_on_unit_1=False, land=False):
        # An instrumented real flock signals the blocking syscall boundary;
        # the test never decides whether a process blocked from elapsed time.
        # Every blocking flock (one per unit the claim waits on) and every
        # unit let go of is a line; a wait on a descriptor (an inotify watch,
        # a pipe) is an error. `join`: the process waits for its threads
        # before it exits, so that a wait that lost is seen letting go of its
        # unit. The lines are os.write's: a thread in print at the exit,
        # holding stdout's buffer, made the interpreter abort (-6).
        # `exit_on_unit_1`: a unit's unlock raises MemoryError, and the exit
        # (atexit) waits for unit-1; stderr is a pipe.
        code = '''
import atexit, fcntl, os, pathlib, sys, threading
sys.path.insert(0, sys.argv[1])
import bazel_gate
failing = sys.argv[4] == "fail"
def observed(fd, operation):
    name = pathlib.Path(os.readlink("/proc/self/fd/" + str(fd))).name
    if name == "lands-waiting":
        # The queue's check, not a step of the gate model; it is told only
        # when a land makes it block.
        if operation == fcntl.LOCK_EX:
            try:
                return fcntl.flock(fd, operation | fcntl.LOCK_NB)
            except BlockingIOError:
                os.write(1, b"wait lands-waiting\\n")
    elif operation == fcntl.LOCK_EX:
        os.write(1, ("wait " + name + "\\n").encode())
    elif operation == fcntl.LOCK_SH:
        os.write(1, ("queue " + name + "\\n").encode())
    elif operation == fcntl.LOCK_UN and name != "admission":
        os.write(1, ("unlock " + name + "\\n").encode())
        if failing:
            raise MemoryError("the unlock failed")
    return fcntl.flock(fd, operation)
def no_read(*args):
    raise AssertionError("the claim read a descriptor to wait")
os.read = no_read
def exiting():
    os.write(1, b"exiting\\n")
    lock = os.open(os.path.join(sys.argv[2], "unit-1"), os.O_WRONLY)
    fcntl.flock(lock, fcntl.LOCK_EX)
    os.close(lock)
if failing:
    atexit.register(exiting)
with bazel_gate.reserve(pathlib.Path(sys.argv[2]), int(sys.argv[3]),
                        flock=observed, land=sys.argv[5] == "land"):
    print("acquired", flush=True)
    sys.stdin.read(1)
if sys.argv[4] == "join":
    for thread in threading.enumerate():
        if thread is not threading.current_thread():
            thread.join()
'''
        mode = "fail" if exit_on_unit_1 else "join" if join else "exit"
        child = subprocess.Popen(
            [sys.executable, "-I", "-c", code,
             str(pathlib.Path(self.gate.__file__).parent), str(self.directory),
             str(units), mode, "land" if land else "other"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE if exit_on_unit_1 else None, text=True)
        self.children.append(child)
        return child

    def kill(self, child):
        # SIGKILL leaves no line: the test writes it, while the gate is
        # blocked, before the signal (a lock the death frees is taken by
        # another gate only after).
        self.gate.trace("%d.1" % child.pid, "killed")
        child.kill()

    def acquired(self, child):
        self.assertEqual(child.stdout.readline().strip(), "wait admission")
        self.assertEqual(child.stdout.readline().strip(), "acquired")

    def queued(self, child):
        """`child` waits for the ticket of the claim before it: a claim calls
        for admission only when its turn comes (gate_queue)."""
        self.assertRegex(child.stdout.readline().strip(),
                         r"^queue [0-9]{12}$")

    def finish(self, child):
        child.stdin.write("x")
        child.stdin.flush()
        self.assertEqual(child.wait(), 0)

    def test_third_full_invocation_waits_and_exit_releases(self):
        first = self.start(2)
        self.acquired(first)
        second = self.start(2)
        self.acquired(second)
        third = self.start(2)
        # Every unit is occupied: it blocks in flock on each of them, which
        # the kernel wakes when the unit is released.
        lines = [self.blocked_on_a_unit(third)]
        # A waiter blocked on a unit keeps admission (the gate before let go
        # of it to wait, and was overtaken for ever by the lights that came
        # after it: formal/README.md, "The gate model"), so whoever comes
        # later queues behind it.
        with open(self.directory / "admission", encoding="utf-8") as lock:
            with self.assertRaises(BlockingIOError):
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        self.finish(first)
        # The first's two units are the two it gets: it waited on both.
        lines += self.claimed(third)
        self.assertLessEqual({"unit-0", "unit-1"}, self.waits(lines))
        self.finish(second)
        self.finish(third)

    def test_full_budget_waiter_holds_later_lights_behind_it(self):
        # The cost of the order: while the waiter needs the whole budget,
        # the units that are free stand idle and a light that comes later
        # waits for the waiter, not for a unit.
        first = self.start(2)
        self.acquired(first)
        waiter = self.start(self.gate.UNITS)
        self.blocked_on_a_unit(waiter)
        light = self.start(1)
        self.queued(light)
        self.finish(first)
        self.claimed(waiter)
        self.finish(waiter)
        self.claimed(light, drops=True, queued=True)
        self.finish(light)

    def blocked(self, child):
        """The line that says `child` blocks on something other than
        admission (the lines of a claimant that waits for a unit)."""
        while True:
            line = child.stdout.readline().strip()
            self.assertTrue(line, "the claimant ended before it blocked")
            self.assertNotEqual(line, "acquired")
            if line != "wait admission":
                return line

    def blocked_on_a_unit(self, child):
        """The first line of `child`'s blocking flock on a unit: its scan is
        over (the claim waits on the units it found occupied, in no order)."""
        line = self.blocked(child)
        self.assertRegex(line, r"^wait unit-[0-9]+$")
        return line

    def claimed(self, child, drops=False, queued=False):
        """Reads `child` to its claim: only waits on units come before it,
        and it waits on none twice (a waiter that a close event woke would
        block on the unit again). Returns the lines.

        `queued`: the claim waited for a ticket, so it calls for admission
        (`wait admission`) only now, when its turn has come.

        `drops`: more units than the claim needs may be released at once
        (one claimant ends while it holds several), so that a wait gets its
        unit after the claim has its weight and lets go of it (`unlock`) on a
        unit it waited on. Otherwise no unit is let go of."""
        lines = []
        while True:
            line = child.stdout.readline().strip()
            self.assertTrue(line, "the claimant ended before it acquired")
            if line == "acquired":
                return lines
            if queued and line == "wait admission":
                continue
            if drops and line.startswith("unlock unit-"):
                self.assertIn("wait " + line[len("unlock "):], lines)
                continue
            self.assertTrue(line.startswith("wait unit-"), line)
            self.assertNotIn(line, lines)
            lines.append(line)

    @staticmethod
    def waits(lines):
        """The units that `lines` say a blocking flock waited on."""
        return {line[len("wait "):] for line in lines
                if line.startswith("wait unit-")}

    def assert_held(self, *indexes):
        """Each unit of `indexes` is locked by someone (not this test)."""
        for index in indexes:
            with open(self.directory / ("unit-%d" % index), "a",
                      encoding="utf-8") as lock:
                with self.assertRaises(BlockingIOError):
                    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)

    def test_full_waiter_is_admitted_before_a_later_light(self):
        # flock has no FIFO, so a claim that let go of admission while it
        # waited was overtaken for ever by lights that came after it
        # (formal/README.md, "The gate model", gate_full_not_starved).
        lights = []
        for _ in range(self.gate.UNITS - 1):
            lights.append(self.start(1))
            self.acquired(lights[-1])
        full = self.start(self.gate.FULL)
        # It takes the unit that is free and blocks on each occupied one.
        self.assertIn(self.blocked_on_a_unit(full),
                      {"wait unit-0", "wait unit-1", "wait unit-2"})
        # The waiter holds admission, so whoever comes later queues behind it.
        with open(self.directory / "admission", encoding="utf-8") as lock:
            with self.assertRaises(BlockingIOError):
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        late = self.start(1)
        self.queued(late)
        self.finish(lights[0])
        # The waiter, not the later light, takes the unit that is free now.
        self.claimed(full)
        self.finish(full)
        self.claimed(late, drops=True, queued=True)
        for child in (late, lights[1], lights[2]):
            self.finish(child)

    def test_only_the_premerge_command_takes_a_land_ticket(self):
        # main names the claim a land's (gate_queue's queue-land) when the
        # command is the pre-merge one, and no other.
        class Stop(Exception):
            pass

        lands = []

        def reserve(directory, units, actor=None, land=None, **rest):
            lands.append(land)
            raise Stop

        # A Bazel that is not there: bazel_gate.py:weight prices a target
        # under //tools/agents: at one unit from the arguments alone (no
        # query), and the presubmit one is full without a query.
        missing = "/missing/bazel"
        for argv, land in (
                ([missing, "test", "--config=presubmit", "//..."], True),
                ([missing, "test", "//tools/agents:x"], False)):
            with self.subTest(argv=argv):
                lands.clear()
                with mock.patch.object(self.gate, "reserve", reserve):
                    with self.assertRaises(Stop):
                        self.gate.main(argv, directory=self.directory)
                self.assertEqual(lands, [land])

    def test_a_land_is_admitted_ahead_of_the_claims_queued_before_it(self):
        # formal/gate_order.tla: the first claim in the queue called for
        # admission and waits for the units; the second is behind its ticket;
        # a land that comes last passes the second (a claim passes
        # `lands-waiting` only while no land waits).
        holder = self.start(self.gate.UNITS)
        self.acquired(holder)
        head = self.start(self.gate.UNITS)
        self.blocked_on_a_unit(head)
        behind = self.start(self.gate.UNITS)
        self.queued(behind)
        land = self.start(self.gate.UNITS, land=True)
        self.assertEqual(land.stdout.readline().strip(), "wait admission")
        self.finish(holder)
        self.claimed(head)
        # The claim queued before the land is at the head of its queue now
        # that the head's ticket has gone, and the land that waits makes it
        # block on `lands-waiting`. The land cannot be admitted before the
        # head lets go of its units, so this is read before that.
        self.assertEqual(behind.stdout.readline().strip(),
                         "wait lands-waiting")
        self.finish(head)
        # The land, not the claim queued before it, has the units next.
        self.claimed(land)
        self.finish(land)
        self.claimed(behind, queued=True)
        self.finish(behind)

    def test_four_light_invocations_share_the_budget(self):
        children = []
        for _ in range(4):
            child = self.start(1)
            self.acquired(child)
            children.append(child)
        for child in children:
            self.finish(child)

    def test_two_remote_invocations_with_local_tests_run_at_once(self):
        units = self.gate.weight(["test", "--config=remote", "//dcfs/..."])
        children = []
        for _ in range(self.gate.UNITS // units):
            child = self.start(units)
            self.acquired(child)
            children.append(child)
        # Finish the children before judging: a failed count must not leave
        # them holding the shard open.
        for child in children:
            self.finish(child)
        self.assertEqual(len(children), 2)

    def test_waiter_blocks_on_every_occupied_unit_and_takes_each_release(self):
        # Four lights hold one unit each. The waiter needs two and blocks on
        # all four at once. Unit-2 is released while unit-0 is still held:
        # the waiter takes it then (its wait on unit-2 returns), not after
        # unit-0 (the gate before 2026-11-01 blocked on unit-0 alone and left
        # unit-2 idle: tools/agents/README.md, "What the order costs"). It
        # keeps it, and takes unit-0 when that comes.
        lights = []
        for _ in range(self.gate.UNITS):
            lights.append(self.start(1))
            self.acquired(lights[-1])
        waiter = self.start(2)
        lines = [self.blocked_on_a_unit(waiter)]
        self.finish(lights[2])
        self.finish(lights[0])
        lines += self.claimed(waiter)
        self.assertLessEqual({"unit-0", "unit-2"}, self.waits(lines))
        self.assert_held(0, 2)
        for child in (waiter, lights[1], lights[3]):
            self.finish(child)

    def test_waiter_takes_free_units_and_blocks_on_every_occupied(self):
        # Lights hold unit-1 and unit-2, with unit-0 released again: the
        # waiter needs all four, takes unit-0 and unit-3 in its scan, and
        # blocks on unit-1 and unit-2 both, not on the units it holds.
        lights = []
        for _ in range(3):
            lights.append(self.start(1))
            self.acquired(lights[-1])
        self.finish(lights[0])
        waiter = self.start(self.gate.UNITS)
        lines = [self.blocked_on_a_unit(waiter)]
        self.assert_held(0, 3)
        self.finish(lights[2])
        self.finish(lights[1])
        lines += self.claimed(waiter)
        self.assertEqual(self.waits(lines), {"unit-1", "unit-2"})
        self.finish(waiter)

    def test_waiters_that_lost_let_go_of_the_units_they_get(self):
        # The light waiter blocks on all four units and gets unit-0. Its
        # waits on the other three go on after its claim is whole: each
        # gets its unit when the light holding it ends, and lets go of it at
        # once, so no unit stays locked by a wait that lost.
        lights = []
        for _ in range(self.gate.UNITS):
            lights.append(self.start(1))
            self.acquired(lights[-1])
        waiter = self.start(1, join=True)
        lines = [self.blocked_on_a_unit(waiter)]
        self.finish(lights[0])
        lines += self.claimed(waiter)
        self.assert_held(0)
        waiter.stdin.write("x")
        waiter.stdin.flush()
        for light in lights[1:]:
            self.finish(light)
        self.assertEqual(waiter.wait(), 0)
        lines += [line.strip() for line in waiter.stdout.read().splitlines()]
        self.assertEqual(self.waits(lines),
                         {"unit-%d" % index for index in range(4)})
        self.assertEqual({line for line in lines if line.startswith("unlock")},
                         {"unlock unit-1", "unlock unit-2", "unlock unit-3"})

    def test_a_lost_wait_that_wakes_while_the_gate_exits_changes_nothing(self):
        # The light waiter has unit-0 and exits with its waits on unit-1,
        # unit-2 and unit-3 still blocked. Its exit (atexit) waits for unit-1
        # too, and the test releases unit-1 only then: the wait on unit-1
        # gets it during the exit, before or after the interpreter begins to
        # finalize (a thread that takes the GIL back then is ended: "will
        # terminate the thread", https://docs.python.org/3.12/c-api/
        # init.html#c.PyEval_RestoreThread), and its unlock raises. The
        # process exits 0 and writes nothing on stderr either way.
        lights = []
        for _ in range(self.gate.UNITS):
            lights.append(self.start(1))
            self.acquired(lights[-1])
        waiter = self.start(1, exit_on_unit_1=True)
        self.blocked_on_a_unit(waiter)
        self.finish(lights[0])
        self.claimed(waiter)
        waiter.stdin.write("x")
        waiter.stdin.flush()
        # A wait's line may come after the claim's: its thread started late.
        line = waiter.stdout.readline().strip()
        while line.startswith("wait unit-"):
            line = waiter.stdout.readline().strip()
        self.assertEqual(line, "exiting")
        self.finish(lights[1])
        self.assertEqual(waiter.wait(), 0)
        self.assertEqual(waiter.stderr.read(), "")
        for light in lights[2:]:
            self.finish(light)

    def test_sigkill_of_a_holder_wakes_the_waiter(self):
        # The kernel removes the locks of a killed process, and that wakes
        # the blocked flock: no event of the holder's is waited for.
        lights = []
        for _ in range(self.gate.UNITS):
            lights.append(self.start(1))
            self.acquired(lights[-1])
        waiter = self.start(2)
        lines = [self.blocked_on_a_unit(waiter)]
        self.kill(lights[0])
        lights[0].wait()
        self.kill(lights[1])
        lights[1].wait()
        lines += self.claimed(waiter)
        self.assertLessEqual({"unit-0", "unit-1"}, self.waits(lines))
        for child in (waiter, lights[2], lights[3]):
            self.finish(child)

    def test_a_release_without_a_close_wakes_the_waiter(self):
        # The wake is the lock going, not a descriptor closing: a holder that
        # unlocks and keeps its descriptor open (no close event, as with the
        # unlock before the close) wakes a waiter that was blocked. The gate
        # waits in a blocking flock, not on an event, so no wake can come
        # before the release it waits for.
        # The holder is this test's own flock, which the model of the gate
        # has no action for: the gate's trace is off for this test.
        self.enterContext(mock.patch.dict(os.environ))
        os.environ.pop(self.gate.TRACE_ENV, None)
        self.directory.mkdir(parents=True)
        holders = [open(self.directory / ("unit-%d" % index), "a",
                        encoding="utf-8") for index in range(self.gate.UNITS)]
        for holder in holders:
            self.addCleanup(holder.close)
            fcntl.flock(holder, fcntl.LOCK_EX)
        waiter = self.start(1)
        self.blocked_on_a_unit(waiter)
        fcntl.flock(holders[0], fcntl.LOCK_UN)
        self.claimed(waiter)
        self.finish(waiter)

    def test_a_close_before_the_unlock_does_not_wake_the_waiter(self):
        # The kernel sends a file's close event before it removes the file's
        # lock (fs/file_table.c, __fput: fsnotify_close, then
        # locks_remove_file), so a waiter woken by the event can find the unit
        # still held. Here a close event comes with no release at all: a
        # second descriptor of the held unit is opened and closed. The gate
        # waits in the flock, not on an event, so it stays blocked, and the
        # unlock that follows, which has no close event, admits it with no
        # second wait on the unit (claimed: a waiter woken by the close would
        # block on it again first).
        # The holder is this test's own flock: the gate's trace is off.
        self.enterContext(mock.patch.dict(os.environ))
        os.environ.pop(self.gate.TRACE_ENV, None)
        self.directory.mkdir(parents=True)
        holders = [open(self.directory / ("unit-%d" % index), "a",
                        encoding="utf-8") for index in range(self.gate.UNITS)]
        for holder in holders:
            self.addCleanup(holder.close)
            fcntl.flock(holder, fcntl.LOCK_EX)
        waiter = self.start(1)
        lines = [self.blocked_on_a_unit(waiter)]
        with open(self.directory / "unit-0", "a", encoding="utf-8"):
            pass
        with open(self.directory / "unit-0", encoding="utf-8") as probe:
            with self.assertRaises(BlockingIOError):
                fcntl.flock(probe, fcntl.LOCK_EX | fcntl.LOCK_NB)
        fcntl.flock(holders[0], fcntl.LOCK_UN)
        lines += self.claimed(waiter)
        self.assertEqual(len(lines), len(set(lines)), lines)
        self.finish(waiter)

    def test_a_release_before_the_scan_is_taken_without_a_wait(self):
        # The holder unlocks (descriptor still open) before the claim starts:
        # the scan finds the unit free and the claim never waits on it.
        self.enterContext(mock.patch.dict(os.environ))
        os.environ.pop(self.gate.TRACE_ENV, None)
        self.directory.mkdir(parents=True)
        holders = [open(self.directory / ("unit-%d" % index), "a",
                        encoding="utf-8") for index in range(self.gate.UNITS)]
        for holder in holders:
            self.addCleanup(holder.close)
            fcntl.flock(holder, fcntl.LOCK_EX)
        fcntl.flock(holders[0], fcntl.LOCK_UN)
        waiter = self.start(1)
        self.assertEqual(waiter.stdout.readline().strip(), "wait admission")
        self.assertEqual(waiter.stdout.readline().strip(), "acquired")
        self.finish(waiter)

    def test_waiter_wakes_on_each_release_it_waits_for(self):
        # The waiter needs every unit and blocks on each at once. Each
        # release wakes the flock on that unit, which keeps it: no wait on a
        # descriptor and no lost wake, since the kernel wakes a blocked flock
        # when the lock goes.
        lights = []
        for _ in range(self.gate.UNITS):
            lights.append(self.start(1))
            self.acquired(lights[-1])
        waiter = self.start(self.gate.UNITS)
        lines = [self.blocked_on_a_unit(waiter)]
        for light in lights:
            self.finish(light)
        lines += self.claimed(waiter)
        self.assertEqual(self.waits(lines),
                         {"unit-%d" % index for index in range(4)})
        self.finish(waiter)

    def test_one_full_and_two_light_invocations_share(self):
        for units in (2, 1, 1):
            child = self.start(units)
            self.acquired(child)
        for child in self.children:
            self.finish(child)

    def test_sigkill_of_a_blocked_waiter_frees_its_claims(self):
        first = self.start(2)
        self.acquired(first)
        # The waiter can claim two free units but needs all four.
        waiter = self.start(4)
        self.blocked_on_a_unit(waiter)
        self.kill(waiter)
        waiter.wait()
        replacement = self.start(2)
        self.acquired(replacement)
        self.finish(replacement)
        self.finish(first)

    def test_sigkill_releases_full_reservation(self):
        child = self.start(2)
        self.acquired(child)
        self.kill(child)
        self.assertEqual(child.wait(), -signal.SIGKILL)
        with self.gate.reserve(self.directory, 4):
            pass

    def test_exception_releases_and_zero_weight_creates_nothing(self):
        with self.assertRaisesRegex(ValueError, "child failed"):
            with self.gate.reserve(self.directory, 2):
                raise ValueError("child failed")
        with self.gate.reserve(self.directory, 4):
            pass
        other = self.directory / "absent"
        with self.gate.reserve(other, 0):
            pass
        self.assertFalse(other.exists())

    @staticmethod
    def name_of(fd):
        return pathlib.Path(os.readlink("/proc/self/fd/%d" % fd)).name

    def waits_of(self, before):
        """The threads started since `before` (threading.enumerate())."""
        return [thread for thread in threading.enumerate()
                if thread not in before]

    def test_a_wait_that_fails_ends_the_claim_with_its_error(self):
        # The scan finds every unit occupied and each wait's blocking flock
        # raises: the claim raises the error, and holds nothing after. The
        # flock is the test's own, which the model of the gate has no
        # action for: the gate's trace is off.
        self.enterContext(mock.patch.dict(os.environ))
        os.environ.pop(self.gate.TRACE_ENV, None)

        def failing(fd, operation):
            if self.name_of(fd) != "admission":
                if operation & fcntl.LOCK_NB:
                    raise BlockingIOError
                raise OSError("the wait failed")
            return fcntl.flock(fd, operation)

        before = threading.enumerate()
        with self.assertRaisesRegex(OSError, "the wait failed"):
            with self.gate.reserve(self.directory, 1, flock=failing):
                pass
        for thread in self.waits_of(before):
            thread.join()
        with self.gate.reserve(self.directory, 4):
            pass

    def test_a_lock_the_claim_does_not_take_is_let_go(self):
        # The scan finds every unit occupied; the waits on unit-0 and unit-1
        # get their (free) units at once, and those on unit-2 and unit-3
        # when the test lets them. The claim of one takes one: the other
        # three are let go of, by the claim or by their threads, and an
        # unlock that fails leaves it to the close. The trace is off.
        self.enterContext(mock.patch.dict(os.environ))
        os.environ.pop(self.gate.TRACE_ENV, None)
        late = threading.Event()
        unlocked = []

        def fake(fd, operation):
            name = self.name_of(fd)
            if name in ("admission", "lands-waiting"):
                return fcntl.flock(fd, operation)
            if operation & fcntl.LOCK_NB:
                raise BlockingIOError
            if operation == fcntl.LOCK_UN:
                unlocked.append(name)
                raise OSError("the unlock failed")
            if name in ("unit-0", "unit-1"):
                return fcntl.flock(fd, operation)
            late.wait()
            return None

        before = threading.enumerate()
        with self.gate.reserve(self.directory, 1, flock=fake) as held:
            self.assertEqual(len(held), 1)
            taken = self.name_of(held[0])
        late.set()
        for thread in self.waits_of(before):
            thread.join()
        self.assertEqual(sorted(unlocked),
                         sorted({"unit-0", "unit-1", "unit-2",
                                 "unit-3"} - {taken}))
        with self.gate.reserve(self.directory, 4):
            pass

    def test_a_lost_wait_whose_unlock_raises_reaches_no_excepthook(self):
        # The claim of one takes unit-0; the waits on unit-1, unit-2 and
        # unit-3 get theirs after it, and their unlock raises MemoryError
        # (what an allocation of the trace's line can raise). Nothing reaches
        # threading.excepthook, which prints on sys.stderr ("the exception
        # is printed out on sys.stderr", https://docs.python.org/3.12/
        # library/threading.html#threading.excepthook): a daemon thread
        # inside a buffered stream at the exit aborts the interpreter
        # (start's comment). The trace is off.
        self.enterContext(mock.patch.dict(os.environ))
        os.environ.pop(self.gate.TRACE_ENV, None)
        hook = self.enterContext(mock.patch.object(threading, "excepthook"))
        late = threading.Event()
        unlocked = []

        def fake(fd, operation):
            name = self.name_of(fd)
            if name in ("admission", "lands-waiting"):
                return fcntl.flock(fd, operation)
            if operation & fcntl.LOCK_NB:
                raise BlockingIOError
            if operation == fcntl.LOCK_UN:
                unlocked.append(name)
                raise MemoryError("the unlock failed")
            if name != "unit-0":
                late.wait()
            return None

        before = threading.enumerate()
        with self.gate.reserve(self.directory, 1, flock=fake) as held:
            self.assertEqual([self.name_of(fd) for fd in held], ["unit-0"])
        late.set()
        for thread in self.waits_of(before):
            thread.join()
        hook.assert_not_called()
        self.assertEqual(sorted(unlocked), ["unit-1", "unit-2", "unit-3"])

    def test_invalid_weights_and_lock_errors_do_not_leak(self):
        for units in (-1, 5):
            with self.assertRaises(ValueError):
                with self.gate.reserve(self.directory, units):
                    pass

        def fail(fd, operation):
            # The admission lock fails; the queue's locks (gate_queue) work.
            if self.name_of(fd) != "admission":
                return fcntl.flock(fd, operation)
            raise OSError("flock failed")

        with self.assertRaisesRegex(OSError, "flock failed"):
            with self.gate.reserve(self.directory, 1, flock=fail):
                pass
        with self.gate.reserve(self.directory, 4):
            pass

    def test_supervisor_holds_locks_and_sigkill_releases_them(self):
        executable = self.directory.parent / "bazel"
        executable.write_text(
            "#!/usr/bin/python3\nimport os, sys\n"
            "assert '--batch' not in sys.argv\nprint('client', flush=True)\n"
            "os.read(0, 1)\n", encoding="utf-8")
        executable.chmod(0o755)
        code = '''
import pathlib, sys
sys.path.insert(0, sys.argv[1])
import bazel_gate
sys.exit(bazel_gate.main([sys.argv[3], "test", "//..."],
                         directory=pathlib.Path(sys.argv[2])))
'''
        child = subprocess.Popen(
            [sys.executable, "-I", "-c", code,
             str(pathlib.Path(self.gate.__file__).parent), str(self.directory),
             str(executable)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            text=True)
        self.children.append(child)
        self.assertEqual(child.stdout.readline().strip(), "client")
        with open(self.directory / "unit-0", encoding="utf-8") as lock:
            with self.assertRaises(BlockingIOError):
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        self.kill(child)
        child.wait()
        child.stdin.write("x")
        child.stdin.flush()
        self.assertEqual(child.stdout.read(), "")
        with self.gate.reserve(self.directory, 4):
            pass

    def test_daemon_outliving_client_does_not_retain_units(self):
        executable = self.directory.parent / "bazel"
        # The client and the server write the lines of the model's
        # ServerStart and ServerExit: no gate sees them.
        executable.write_text(
            "#!/usr/bin/python3\nimport json, os\n"
            "def event(name):\n"
            "    path = os.environ.get('DCFS_BAZEL_GATE_TRACE')\n"
            "    if path:\n"
            "        line = json.dumps({'s': '%d.1' % gate, 'ev': name})\n"
            "        flags = os.O_WRONLY | os.O_APPEND | os.O_CREAT\n"
            "        fd = os.open(path, flags)\n"
            "        os.write(fd, (line + '\\n').encode())\n"
            "        os.close(fd)\n"
            "gate = os.getppid()\nevent('server_started')\n"
            "if os.fork():\n    os._exit(0)\n"
            "print('daemon', flush=True)\nos.read(0, 1)\n"
            "event('server_exited')\n"
            "print('done', flush=True)\nos._exit(0)\n",
            encoding="utf-8")
        executable.chmod(0o755)
        code = '''
import pathlib, sys
sys.path.insert(0, sys.argv[1])
import bazel_gate
sys.exit(bazel_gate.main([sys.argv[3], "test", "//..."],
                         directory=pathlib.Path(sys.argv[2])))
'''
        child = subprocess.Popen(
            [sys.executable, "-I", "-c", code,
             str(pathlib.Path(self.gate.__file__).parent), str(self.directory),
             str(executable)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            text=True)
        self.children.append(child)
        client_exited = False
        try:
            self.assertEqual(child.stdout.readline().strip(), "daemon")
            self.assertEqual(child.wait(), 0)
            client_exited = True
            for index in range(self.gate.UNITS):
                with open(self.directory / ("unit-%d" % index), "a",
                          encoding="utf-8") as lock:
                    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            # The same through the gate's own claim, which the trace sees.
            with self.gate.reserve(self.directory, self.gate.UNITS):
                pass
        finally:
            child.stdin.write("x")
            child.stdin.flush()
            if client_exited:
                self.assertEqual(child.stdout.readline().strip(), "done")

    def test_query_exec_takes_no_units_and_preserves_exit_status(self):
        executable = self.directory.parent / "bazel"
        executable.write_text(
            "#!/usr/bin/python3\nimport sys\n"
            "assert sys.argv[1:] == ['query', '//...']\nsys.exit(7)\n",
            encoding="utf-8")
        executable.chmod(0o755)
        code = '''
import pathlib, sys
sys.path.insert(0, sys.argv[1])
import bazel_gate
sys.exit(bazel_gate.main([sys.argv[3], "query", "//..."],
                         directory=pathlib.Path(sys.argv[2])))
'''
        done = subprocess.run(
            [sys.executable, "-I", "-c", code,
             str(pathlib.Path(self.gate.__file__).parent), str(self.directory),
             str(executable)], check=False)
        self.assertEqual(done.returncode, 7)
        self.assertFalse(self.directory.exists())

    def test_unmetered_commands_pass_their_arguments_on_unchanged(self):
        # A command that takes no units gets no resource caps and no claim,
        # and the client sees the arguments as they were given, startup
        # options included.
        args_file = self.directory.parent / "args"
        executable = self.fake_client(
            "import json, sys\n"
            "with open(%r, 'w') as out:\n"
            "    json.dump(sys.argv[1:], out)\n" % str(args_file))
        for args in (["query", "//..."],
                     ["--output_base=/x", "info", "output_base"],
                     ["--nobatch", "shutdown"],
                     ["--batch", "query", "//..."]):
            with self.subTest(args=args):
                self.assertEqual(self.run_main(executable, *args), 0)
                self.assertEqual(
                    json.loads(args_file.read_text(encoding="utf-8")), args)
                self.assertFalse(self.directory.exists())

    def test_clean_takes_no_units_and_passes_its_arguments_on_unchanged(self):
        # A claim creates the slots directory (the query test above): none
        # is made, and the client sees no resource caps.
        args_file = self.directory.parent / "args"
        executable = self.fake_client(
            "import json, sys\n"
            "with open(%r, 'w') as out:\n"
            "    json.dump(sys.argv[1:], out)\n" % str(args_file))
        for args in (["clean"], ["clean", "--expunge"],
                     ["--output_base=/x", "clean", "--async"]):
            with self.subTest(args=args):
                self.assertEqual(self.run_main(executable, *args), 0)
                self.assertEqual(
                    json.loads(args_file.read_text(encoding="utf-8")), args)
                self.assertFalse(self.directory.exists())

    def test_supervisor_forwards_signals_and_returns_client_status(self):
        executable = self.directory.parent / "bazel"
        code = '''
import pathlib, sys
sys.path.insert(0, sys.argv[1])
import bazel_gate
sys.exit(bazel_gate.main([sys.argv[3], "test", "//..."],
                         directory=pathlib.Path(sys.argv[2])))
'''
        for signum in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP,
                       signal.SIGQUIT):
            with self.subTest(signum=signum):
                executable.write_text(
                    "#!/usr/bin/python3\nimport os, signal\n"
                    "signal.signal(%d, signal.SIG_DFL)\n" % signum +
                    "print('client', flush=True)\nos.read(0, 1)\n",
                    encoding="utf-8")
                executable.chmod(0o755)
                child = subprocess.Popen(
                    [sys.executable, "-I", "-c", code,
                     str(pathlib.Path(self.gate.__file__).parent),
                     str(self.directory), str(executable)],
                    stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
                self.children.append(child)
                self.assertEqual(child.stdout.readline().strip(), "client")
                child.send_signal(signum)
                self.assertEqual(child.wait(), 128 + signum)
                with self.gate.reserve(self.directory, self.gate.UNITS):
                    pass

    def test_signals_cancel_unit_wait_without_starting_client(self):
        holder = self.start(3)
        self.acquired(holder)
        code = '''
import fcntl, os, pathlib, sys
sys.path.insert(0, sys.argv[1])
import bazel_gate
reserve = bazel_gate.reserve
def observed(fd, operation):
    if operation == fcntl.LOCK_EX:
        name = pathlib.Path(os.readlink("/proc/self/fd/" + str(fd))).name
        if name != "lands-waiting":
            os.write(1, ("wait " + name + "\\n").encode())
    return fcntl.flock(fd, operation)
def no_read(*args):
    raise AssertionError("the claim read a descriptor to wait")
os.read = no_read
bazel_gate.reserve = lambda directory, units, actor, **rest: reserve(
    directory, units, flock=observed, actor=actor, **rest)
sys.exit(bazel_gate.main(["/must-not-start/bazel", "test", "//..."],
                         directory=pathlib.Path(sys.argv[2])))
'''
        for signum in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP,
                       signal.SIGQUIT):
            with self.subTest(signum=signum):
                child = subprocess.Popen(
                    [sys.executable, "-I", "-c", code,
                     str(pathlib.Path(self.gate.__file__).parent),
                     str(self.directory)], stdin=subprocess.PIPE,
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
                self.children.append(child)
                self.addCleanup(child.stderr.close)
                self.assertEqual(child.stdout.readline().strip(),
                                 "wait admission")
                self.assertRegex(child.stdout.readline().strip(),
                                 r"^wait unit-[012]$")
                child.send_signal(signum)
                self.assertEqual(child.wait(), 128 + signum)
                self.assertEqual(child.stderr.read(), "")
                # The cancelled waiter held admission: its files closing is
                # what lets go of it.
                for name in ("admission", "unit-3"):
                    with open(self.directory / name, encoding="utf-8") as lock:
                        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        self.finish(holder)

    def fake_client(self, body):
        executable = self.directory.parent / "bazel"
        executable.write_text("#!/usr/bin/python3\n" + body, encoding="utf-8")
        executable.chmod(0o755)
        return str(executable)

    def run_main(self, executable, *command):
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            status = self.gate.main([executable] + list(
                command or ("test", "//...")), directory=self.directory)
        self.assertEqual(err.getvalue(), "")
        return status

    # `bazel run` with a fake client. As Bazel does, the client runs the
    # program itself, unless --script_path names a file: then it writes a
    # script that execs the program with the run's arguments and "$@", and
    # runs nothing (`bazel help run`; the script's shape was read from a real
    # `bazel run --script_path`).
    def fake_run(self, program_body, client_prefix=""):
        program = self.directory.parent / "program.py"
        program.write_text("#!/usr/bin/python3\n" + program_body,
                           encoding="utf-8")
        program.chmod(0o755)
        return self.fake_client(
            client_prefix +
            "import os, shlex, sys\n"
            "args = sys.argv[1:]\n"
            "assert args[0] == 'run', args\n"
            "rest = args[args.index('--') + 1:] if '--' in args else []\n"
            "command = [%r] + rest\n"
            "paths = [a for a in args if a.startswith('--script_path=')]\n"
            "if not paths:\n"
            "    os.execv(command[0], command)\n"
            "path = paths[0].split('=', 1)[1]\n"
            "with open(path, 'w') as out:\n"
            "    out.write('#!/bin/sh\\nexec %%s \"$@\"\\n' %% shlex.join("
            "command))\n"
            "os.chmod(path, 0o755)\n" % str(program))

    def start_run(self, executable, *program_args):
        code = '''
import pathlib, sys
sys.path.insert(0, sys.argv[1])
import bazel_gate
sys.exit(bazel_gate.main([sys.argv[3], "run", "//x", "--"] + sys.argv[4:],
                         directory=pathlib.Path(sys.argv[2])))
'''
        child = subprocess.Popen(
            [sys.executable, "-I", "-c", code,
             str(pathlib.Path(self.gate.__file__).parent), str(self.directory),
             executable, *program_args], stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, text=True)
        self.children.append(child)
        return child

    def test_run_program_holds_no_units(self):
        # formal/gate.tla (ProgramHoldsNothing): the run's units are
        # let go before its program runs, so a gate the program starts is not
        # counted against them.
        child = self.start_run(self.fake_run(
            "import os\nprint('program', flush=True)\nos.read(0, 1)\n"))
        self.assertEqual(child.stdout.readline().strip(), "program")
        for index in range(self.gate.UNITS):
            with open(self.directory / ("unit-%d" % index), "a",
                      encoding="utf-8") as lock:
                try:
                    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                except BlockingIOError:
                    self.fail("unit-%d is held while the program runs" % index)
        child.stdin.write("x")
        child.stdin.flush()
        self.assertEqual(child.wait(), 0)

    def test_run_program_gets_its_arguments_stdin_and_status(self):
        child = self.start_run(self.fake_run(
            "import os, sys\nprint(sys.argv[1:], flush=True)\n"
            "print(os.read(0, 1).decode(), flush=True)\nsys.exit(3)\n"),
                               "a", "b c", "--config=fast")
        self.assertEqual(child.stdout.readline().strip(),
                         "['a', 'b c', '--config=fast']")
        child.stdin.write("x")
        child.stdin.flush()
        self.assertEqual(child.stdout.readline().strip(), "x")
        self.assertEqual(child.wait(), 3)

    def test_run_signal_reaches_the_program(self):
        for signum in (signal.SIGINT, signal.SIGTERM):
            with self.subTest(signum=signum):
                child = self.start_run(self.fake_run(
                    "import os, signal, sys\n"
                    "def handler(signum, frame):\n"
                    "    os.write(1, b'signal\\n')\n"
                    "    sys.exit(5)\n"
                    "signal.signal(%d, handler)\n" % signum +
                    "print('program', flush=True)\nos.read(0, 1)\n"))
                self.assertEqual(child.stdout.readline().strip(), "program")
                child.send_signal(signum)
                self.assertEqual(child.stdout.readline().strip(), "signal")
                self.assertEqual(child.wait(), 5)

    def test_run_program_starts_a_nested_gate(self):
        # The program runs Bazel through the gate again (formal/gate.tla,
        # Parents): the nested gate's begin line names this one. Another gate
        # holds two units and the run weighs two, so the nested gate (two)
        # fits only if the run let go of its units. The program says so
        # before it starts the nested gate, which would otherwise wait.
        holder = self.start(2)
        self.acquired(holder)
        nested = self.directory.parent / "nested" / "bazel"
        nested.parent.mkdir()
        nested.write_text("#!/usr/bin/python3\nprint('nested', flush=True)\n",
                          encoding="utf-8")
        nested.chmod(0o755)
        child = self.start_run(self.fake_run(
            "import fcntl, pathlib, sys\n"
            "sys.path.insert(0, sys.argv[1])\n"
            "import bazel_gate\n"
            "free = 0\n"
            "for index in range(bazel_gate.UNITS):\n"
            "    path = pathlib.Path(sys.argv[2]) / ('unit-%d' % index)\n"
            "    with open(path, 'a') as lock:\n"
            "        try:\n"
            "            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)\n"
            "            free += 1\n"
            "        except BlockingIOError:\n"
            "            pass\n"
            "if free < bazel_gate.FULL:\n"
            "    print('only %d units are free' % free, flush=True)\n"
            "    sys.exit(9)\n"
            "sys.exit(bazel_gate.main([sys.argv[3], 'test', '//...'],\n"
            "                         directory=pathlib.Path(sys.argv[2])))\n"),
                               str(pathlib.Path(self.gate.__file__).parent),
                               str(self.directory), str(nested))
        self.assertEqual(child.stdout.readline().strip(), "nested")
        self.assertEqual(child.wait(), 0)
        self.finish(holder)

    # The marker of a held claim (formal/README.md, "The gate model"): while a
    # gate holds a claim, the clients it runs carry DCFS_GATE_CLAIM, the
    # gate's process id and the start time of that process; a gate started
    # with it set refuses at once, for it would wait for units its own parent
    # holds.
    CLAIM_ENV = "DCFS_GATE_CLAIM"

    def start_time_of(self, pid):
        """Field 22 of /proc/PID/stat (the kernel's
        Documentation/filesystems/proc.rst, Table 1-4: start_time), read after
        the last ')' because the name of the process may hold spaces and
        parentheses."""
        text = pathlib.Path("/proc/%d/stat" % pid).read_text(encoding="utf-8")
        return text[text.rindex(")") + 2:].split()[19]

    def start_main(self, executable, *command):
        code = '''
import pathlib, sys
sys.path.insert(0, sys.argv[1])
import bazel_gate
sys.exit(bazel_gate.main(sys.argv[3:], directory=pathlib.Path(sys.argv[2])))
'''
        child = subprocess.Popen(
            [sys.executable, "-I", "-c", code,
             str(pathlib.Path(self.gate.__file__).parent), str(self.directory),
             executable, *command], stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, text=True)
        self.children.append(child)
        return child

    def main_with_marker(self, marker, executable, *command):
        """main in this process with CLAIM_ENV set to `marker`: (status,
        what it wrote to stderr)."""
        err = io.StringIO()
        with mock.patch.dict(os.environ, {self.CLAIM_ENV: marker}):
            with contextlib.redirect_stderr(err):
                status = self.gate.main([executable] + list(command),
                                        directory=self.directory)
        return status, err.getvalue()

    def test_clients_of_a_claim_carry_the_marker(self):
        # The client holds the gate alive until the test has read the start
        # time of its process.
        child = self.start_main(self.fake_client(
            "import json, os, sys\n"
            "print(json.dumps(os.environ.get('DCFS_GATE_CLAIM')), flush=True)\n"
            "sys.stdin.read(1)\n"), "test", "//...")
        marker = json.loads(child.stdout.readline())
        self.assertEqual(marker, "%d:%s" % (child.pid,
                                            self.start_time_of(child.pid)))
        self.finish(child)

    def nested_gate_under_a_claim(self, client_env):
        """Runs a gate whose client starts a gate (with `client_env` as its
        environment, or its own when None) while another gate, in a
        directory of its own, holds admission, and returns the outcome the
        client saw: {"blocked": True} when the nested gate waited for
        admission, else its status and stderr; and the outer gate's pid."""
        # A gate that went on would block on the admission, and the client
        # would see "wait" first. The client is the first to know (stdout of
        # the nested gate), so nothing is decided by time.
        other = self.directory.parent / "other"
        other.mkdir()
        script = self.directory.parent / "nested_gate.py"
        gate_directory = str(pathlib.Path(self.gate.__file__).parent)
        # The gate's directory goes into the script, not into the client's
        # text: under a remote executor it is a runfiles path that has
        # "bazel_gate" in it, and the client would be taken for a wrapper.
        script.write_text('''
import fcntl, pathlib, sys
sys.path.insert(0, GATE_DIRECTORY)
import bazel_gate
reserve = bazel_gate.reserve
def observed(fd, operation):
    if operation == fcntl.LOCK_EX:
        print("wait", flush=True)
    return fcntl.flock(fd, operation)
bazel_gate.reserve = lambda directory, units, actor, **rest: reserve(
    directory, units, flock=observed, actor=actor, **rest)
sys.exit(bazel_gate.main(["/must-not-start/bazel", "build", "//x"],
                         directory=pathlib.Path(sys.argv[1])))
'''.replace("GATE_DIRECTORY", repr(gate_directory)), encoding="utf-8")
        # The client names the script by its path: a client whose text
        # mentions the gate is taken for a wrapper of it.
        client = self.fake_client(
            "import json, os, subprocess, sys\n"
            "nested = subprocess.Popen([sys.executable, '-I', %r, "
            "%r], stdout=subprocess.PIPE, stderr=subprocess.PIPE, "
            "text=True, env=%r)\n"
            "if nested.stdout.readline().strip() == 'wait':\n"
            "    nested.kill()\n"
            "    nested.wait()\n"
            "    result = {'blocked': True}\n"
            "else:\n"
            "    result = {'blocked': False, 'status': nested.wait(),\n"
            "              'stderr': nested.stderr.read()}\n"
            "nested.stdout.close()\n"
            "nested.stderr.close()\n"
            "print(json.dumps(result), flush=True)\n"
            % (str(script), str(other), client_env))
        with open(other / "admission", "a", encoding="utf-8") as third:
            fcntl.flock(third, fcntl.LOCK_EX)
            outer = self.start_main(client, "test", "//...")
            result = json.loads(outer.stdout.readline())
            self.assertEqual(outer.wait(), 0)
        return result, outer.pid, other

    def test_a_gate_started_under_a_held_claim_is_refused_at_once(self):
        result, pid, other = self.nested_gate_under_a_claim(None)
        self.assertEqual(result["blocked"], False,
                         "the nested gate queued for admission")
        self.assertEqual(result["status"], 1)
        self.assertIn("a gate started under a held claim would wait for "
                      "units its own parent holds", result["stderr"])
        self.assertIn("pid %d" % pid, result["stderr"])
        self.assertIn("docs/rules/process/fail-no-answer.md",
                      result["stderr"])
        self.assertIn("docs/rules/process/parallelism-and-budget.md",
                      result["stderr"])
        # It took no claim: it made no unit file.
        self.assertFalse((other / "unit-0").exists())

    def test_a_client_that_clears_its_environment_is_not_refused(self):
        # The limit of the refusal (README, "A gate under a held claim"): it
        # reads the marker in the environment, so a client that starts the
        # gate under `env -i`, a wrapper that rebuilds the environment or a
        # sudo that resets it takes the marker away, and the gate goes on to
        # wait for admission as it did before the marker, with no message.
        # The test records the gap; closing it is another step.
        result, _, other = self.nested_gate_under_a_claim({})
        self.assertEqual(result, {"blocked": True})

    def test_the_holder_itself_is_refused_with_the_right_start_time(self):
        marker = "%d:%s" % (os.getpid(), self.start_time_of(os.getpid()))
        ran = self.directory.parent / "ran"
        client = self.fake_client("open(%r, 'w').close()\n" % str(ran))
        # This process is no gate of the trace, so the gate it refuses has no
        # parent there; the refusal of a gate a client started is traced and
        # checked by the test of the nested gate.
        with mock.patch.dict(os.environ):
            os.environ.pop(self.gate.TRACE_ENV, None)
            status, err = self.main_with_marker(
                marker, client, "test", "//...")
        self.assertEqual(status, 1)
        self.assertIn("pid %d" % os.getpid(), err)
        self.assertIn("docs/rules/process/fail-no-answer.md", err)
        self.assertFalse(ran.exists())
        self.assertFalse(self.directory.exists())

    def test_a_marker_of_a_reused_pid_or_a_dead_process_is_ignored(self):
        # A live pid with the wrong start time is another process that has
        # the number now: no holder. So is a pid that is gone.
        gone = subprocess.Popen([sys.executable, "-I", "-c", "pass"])
        gone.wait()
        ticks = int(self.start_time_of(os.getpid()))
        ran = self.directory.parent / "ran"
        client = self.fake_client("open(%r, 'w').close()\n" % str(ran))
        for marker in ("%d:%d" % (os.getpid(), ticks + 1),
                       "%d:%d" % (os.getpid(), ticks - 1),
                       "%d:%d" % (gone.pid, ticks)):
            with self.subTest(marker=marker):
                ran.unlink(missing_ok=True)
                status, err = self.main_with_marker(
                    marker, client, "test", "//...")
                self.assertEqual((status, err), (0, ""))
                self.assertTrue(ran.exists())

    def test_a_malformed_marker_is_not_a_holder_and_is_traced(self):
        ran = self.directory.parent / "ran"
        client = self.fake_client("open(%r, 'w').close()\n" % str(ran))
        pid = os.getpid()
        for marker in ("garbage", "12", "a:b", "12:", ":34", "1:2:3",
                       "%d:x" % pid, "x:%s" % self.start_time_of(pid),
                       "-1:5", "%d: %s" % (pid, self.start_time_of(pid))):
            with self.subTest(marker=marker):
                ran.unlink(missing_ok=True)
                trace_file = self.directory.parent / "marker.jsonl"
                trace_file.unlink(missing_ok=True)
                with mock.patch.dict(os.environ, {
                        self.gate.TRACE_ENV: str(trace_file)}):
                    status, err = self.main_with_marker(
                        marker, client, "test", "//...")
                self.assertEqual((status, err), (0, ""))
                self.assertTrue(ran.exists())
                lines = [json.loads(line) for line in
                         trace_file.read_text(encoding="utf-8").splitlines()]
                begin = [line for line in lines if line["ev"] == "begin"]
                self.assertEqual(begin[0]["marker"], "malformed")

    def test_a_stale_marker_is_traced(self):
        gone = subprocess.Popen([sys.executable, "-I", "-c", "pass"])
        gone.wait()
        trace_file = self.directory.parent / "stale.jsonl"
        client = self.fake_client("pass\n")
        with mock.patch.dict(os.environ, {
                self.gate.TRACE_ENV: str(trace_file)}):
            status, err = self.main_with_marker(
                "%d:1" % gone.pid, client, "test", "//...")
        self.assertEqual((status, err), (0, ""))
        lines = [json.loads(line) for line in
                 trace_file.read_text(encoding="utf-8").splitlines()]
        self.assertEqual(
            [line["marker"] for line in lines if line["ev"] == "begin"],
            ["stale"])

    def test_the_name_of_a_process_cannot_move_the_start_time(self):
        # The second field of stat is the name in parentheses, and
        # prctl(2) PR_SET_NAME lets it hold spaces and ')'. Splitting the
        # line on spaces would take a field of the name for the start time.
        child = subprocess.Popen(
            [sys.executable, "-I", "-c",
             "import ctypes, os, sys\n"
             "text = open('/proc/self/stat').read()\n"
             "print(text.split()[21], flush=True)\n"
             "PR_SET_NAME = 15\n"
             "ctypes.CDLL(None).prctl(PR_SET_NAME, b'a) S 1 2 (3')\n"
             "print(open('/proc/self/stat').read().split(')')[0], "
             "flush=True)\n"
             "sys.stdin.read(1)\n"], stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, text=True)
        self.children.append(child)
        before = child.stdout.readline().strip()
        renamed = child.stdout.readline()
        self.assertIn("(a", renamed)
        self.assertEqual(self.gate.process_start_time(child.pid), before)

    def test_run_program_has_no_marker_and_its_nested_gate_claims(self):
        # The claim is let go before a run's program starts, so the program
        # holds no unit: the build's client carries the marker and the program
        # does not, and the gate the program starts claims as any other would.
        nested = self.directory.parent / "nested" / "bazel"
        nested.parent.mkdir()
        nested.write_text("#!/usr/bin/python3\nprint('nested', flush=True)\n",
                          encoding="utf-8")
        nested.chmod(0o755)
        seen = self.directory.parent / "client-marker"
        child = self.start_run(self.fake_run(
            "import json, os, pathlib, sys\n"
            "sys.path.insert(0, sys.argv[1])\n"
            "import bazel_gate\n"
            "print(json.dumps(os.environ.get('DCFS_GATE_CLAIM')), "
            "flush=True)\n"
            "sys.exit(bazel_gate.main([sys.argv[3], 'build', '//x'],\n"
            "                         directory=pathlib.Path(sys.argv[2])))\n",
            client_prefix="open(%r, 'w').write(__import__('os').environ.get("
            "'DCFS_GATE_CLAIM', 'unset'))\n" % str(seen)),
                               str(pathlib.Path(self.gate.__file__).parent),
                               str(self.directory), str(nested))
        self.assertIsNone(json.loads(child.stdout.readline()))
        self.assertEqual(child.stdout.readline().strip(), "nested")
        self.assertEqual(child.wait(), 0)
        # The gate is gone, so its start time cannot be read now: the shape
        # is checked here, and its value in the test of the claim's clients.
        self.assertRegex(seen.read_text(encoding="utf-8"),
                         r"^%d:[0-9]+$" % child.pid)

    # The rule that a signal between two clients is not dropped, with a `run`
    # as the first client, whose program follows its build as the next
    # client: a signal that comes once `child` names no client reaches the
    # program, and one that comes after a wait returned is lost
    # (README, bazel_gate).
    PROGRAM_WAITS_FOR_SIGTERM = (
        "import os, signal, sys\n"
        "os.read(0, 1)\n"
        "got = signal.sigtimedwait([signal.SIGTERM], 0)\n"
        "sys.exit(5 if got else 8)\n")

    def script_popen(self, signalled=False):
        """subprocess.Popen, but the run's script starts with SIGTERM
        blocked (a mask survives exec) and a stdin that the gate's `wait`
        closes, which it does after it sent what it had queued for the
        program. The program reads the signal with sigtimedwait when its stdin
        ends, so that a signal that did not reach it fails the test (status
        8) instead of hanging it, and no timer decides. With `signalled`, the
        handler runs inside the Popen of the script."""

        class ScriptPopen(subprocess.Popen):

            def __init__(self, command, *args, **kwargs):
                self.sent = None
                if command[0].endswith("run.sh"):
                    kwargs["preexec_fn"] = lambda: signal.pthread_sigmask(
                        signal.SIG_BLOCK, [signal.SIGTERM])
                    read, self.sent = os.pipe()
                    kwargs["stdin"] = read
                super().__init__(command, *args, **kwargs)
                if self.sent is not None:
                    os.close(read)
                    if signalled:
                        os.kill(os.getpid(), signal.SIGTERM)

            def wait(self, *args, **kwargs):
                if self.sent is not None:
                    os.close(self.sent)
                    self.sent = None
                return super().wait(*args, **kwargs)

        return ScriptPopen

    def test_signal_while_the_program_starts_is_queued_for_it(self):
        # The handler runs inside the Popen of the script, after the claim
        # was let go: `child` is reset and `launching` is set, so the signal
        # waits in `pending`, as for the first client.
        client = self.fake_run(self.PROGRAM_WAITS_FOR_SIGTERM)

        with mock.patch.object(subprocess, "Popen", self.script_popen(True)):
            self.assertEqual(self.run_main(client, "run", "//x", "--"), 5)
        with self.gate.reserve(self.directory, self.gate.UNITS):
            pass

    def test_signal_before_the_claim_of_a_run_is_let_go_is_queued_for_it(
            self):
        # The handler runs right before the `released` line, once the build
        # was reaped: the same.
        client = self.fake_run(self.PROGRAM_WAITS_FOR_SIGTERM)
        trace = self.gate.trace
        signalled = []

        def signalling_trace(actor, event, **fields):
            if event == "released" and not signalled:
                signalled.append(True)
                signal.raise_signal(signal.SIGTERM)
            trace(actor, event, **fields)

        with mock.patch.object(subprocess, "Popen", self.script_popen()):
            with mock.patch.object(self.gate, "trace", signalling_trace):
                self.assertEqual(self.run_main(client, "run", "//x", "--"), 5)
        self.assertEqual(signalled, [True])

    def test_signal_after_a_wait_of_a_run_is_lost_and_status_is_the_programs(
            self):
        # After the build's child.wait() returned, and after the program's:
        # no other client follows the program, and the build's is gone, so
        # forward does nothing and the status is the program's. (`more`,
        # which makes the gate cancel instead, is only for the pre-merge
        # run's clients.)
        client = self.fake_run("import sys\nsys.exit(4)\n")
        real = subprocess.Popen
        signalled = []

        for name, script in (("the build's", False), ("the program's", True)):
            class AfterWait(real):

                def wait(self, *args, **kwargs):
                    status = super().wait(*args, **kwargs)
                    if (self.args[0].endswith("run.sh") == script and
                            not signalled):
                        signalled.append(True)
                        os.kill(os.getpid(), signal.SIGTERM)
                    return status

            with self.subTest(name):
                del signalled[:]
                with mock.patch.object(subprocess, "Popen", AfterWait):
                    self.assertEqual(
                        self.run_main(client, "run", "//x", "--"), 4)
                self.assertEqual(signalled, [True])

    def test_signal_while_the_client_starts_is_queued_for_it(self):
        # The handler runs inside Popen's constructor: `launching` is set
        # and `child` is not bound, so the signal waits in `pending`
        # (formal/gate.tla, SigQueue). The client dies of it.
        client = self.fake_client("import signal\nsignal.pause()\n")

        class SignalledPopen(subprocess.Popen):

            def __init__(self, *args, **kwargs):
                super().__init__(*args, **kwargs)
                os.kill(os.getpid(), signal.SIGTERM)

        with mock.patch.object(subprocess, "Popen", SignalledPopen):
            self.assertEqual(self.run_main(client), 128 + signal.SIGTERM)
        with self.gate.reserve(self.directory, self.gate.UNITS):
            pass

    def test_signal_between_binding_the_client_and_its_trace_line_is_forwarded(
            self):
        # The handler runs after `with Popen(...) as child` bound `child` and
        # before main wrote the `spawned` line: forward sends the signal and
        # writes its line first (formal/gate.tla, SigChild; the trace spec
        # takes the line for the model's Spawn, Bind and SigChild).
        client = self.fake_client("import signal\nsignal.pause()\n")
        trace = self.gate.trace
        signalled = []

        def signalling_trace(actor, event, **fields):
            if event == "spawned" and not signalled:
                signalled.append(True)
                # The signal module's docs do not say when the handler runs;
                # //formal:trace_gate_test shows that it has run before
                # raise_signal returns (the trace has `forwarded` first).
                signal.raise_signal(signal.SIGTERM)
            trace(actor, event, **fields)

        with mock.patch.object(self.gate, "trace", signalling_trace):
            self.assertEqual(self.run_main(client), 128 + signal.SIGTERM)
        self.assertEqual(signalled, [True])

    def test_signal_after_wait_returns_is_lost_and_status_is_the_clients(self):
        # README, bazel_gate: from child.wait() returning until the handlers
        # are restored, forward calls send_signal on a client that has
        # exited, which does nothing (formal/gate.tla, SigChild).
        client = self.fake_client("")
        real = subprocess.Popen
        reserve = self.gate.reserve
        signalled = []

        def once():
            if not signalled:
                signalled.append(True)
                os.kill(os.getpid(), signal.SIGTERM)

        class AfterWait(real):

            def wait(self, *args, **kwargs):
                status = super().wait(*args, **kwargs)
                once()
                return status

        class AfterBody(real):

            def __exit__(self, *args):
                once()
                return super().__exit__(*args)

        @contextlib.contextmanager
        def after_release(*args, **kwargs):
            with reserve(*args, **kwargs) as held:
                yield held
            once()

        for name, patch in (
                ("while child.wait returns", ("Popen", AfterWait)),
                ("leaving the with of Popen", ("Popen", AfterBody)),
                ("after the claim is released", ("reserve", after_release))):
            with self.subTest(name):
                del signalled[:]
                target = subprocess if patch[0] == "Popen" else self.gate
                with mock.patch.object(target, *patch):
                    self.assertEqual(self.run_main(client), 0)
                self.assertEqual(signalled, [True])

    def test_signal_with_a_whole_claim_cancels_before_the_client(self):
        reserve = self.gate.reserve

        @contextlib.contextmanager
        def signalled(*args, **kwargs):
            with reserve(*args, **kwargs) as held:
                os.kill(os.getpid(), signal.SIGTERM)
                yield held

        with mock.patch.object(self.gate, "reserve", signalled):
            self.assertEqual(self.run_main("/must-not-start/bazel"),
                             128 + signal.SIGTERM)
        with self.gate.reserve(self.directory, self.gate.UNITS):
            pass

    def test_second_signal_while_cancelling_still_releases(self):
        reserve = self.gate.reserve

        @contextlib.contextmanager
        def twice(*args, **kwargs):
            with reserve(*args, **kwargs) as held:
                try:
                    os.kill(os.getpid(), signal.SIGTERM)
                finally:
                    os.kill(os.getpid(), signal.SIGHUP)
                yield held

        with mock.patch.object(self.gate, "reserve", twice):
            self.assertEqual(self.run_main("/must-not-start/bazel"),
                             128 + signal.SIGHUP)
        with self.gate.reserve(self.directory, self.gate.UNITS):
            pass

    def test_unknown_previous_handlers_restore_default_on_spawn_error(self):
        real_signal = signal.signal
        calls = []

        def unknown_previous(signum, handler):
            calls.append((signum, handler))
            previous = real_signal(signum, handler)
            return None if callable(handler) else previous

        with contextlib.ExitStack() as cleanup:
            for signum in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP,
                           signal.SIGQUIT):
                cleanup.callback(real_signal, signum, signal.getsignal(signum))
            cleanup.callback(setattr, signal, "signal", real_signal)
            signal.signal = unknown_previous
            with contextlib.redirect_stderr(io.StringIO()):
                result = self.gate.main(["/missing/bazel", "test", "//..."],
                                        directory=self.directory)
            self.assertEqual(result, 1)
            self.assertEqual([handler for _, handler in calls[-4:]],
                             [signal.SIG_DFL] * 4)

    def test_missing_command_is_an_argparse_error(self):
        with contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as error:
                self.gate.main([], directory=self.directory)
        self.assertEqual(error.exception.code, 2)
        self.assertFalse(self.directory.exists())

    def test_help_prints_the_gate_usage_and_starts_no_bazel(self):
        # The gate's --help must not exec `bazel --help`, which downloads
        # Bazel where none is installed (direct_invocation_test).
        for flag in ("--help", "-h"):
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                with self.assertRaises(SystemExit) as error:
                    self.gate.main([flag], directory=self.directory)
            self.assertEqual(error.exception.code, 0)
            self.assertIn("usage:", out.getvalue())
            self.assertFalse(self.directory.exists())

    def test_exec_error_is_reported_and_releases(self):
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            code = self.gate.main(["/missing/bazel", "test", "//..."],
                                  directory=self.directory)
        self.assertNotEqual(code, 0)
        self.assertIn("/missing/bazel", err.getvalue())
        with self.gate.reserve(self.directory, 4):
            pass

    def test_ambiguous_startup_is_reported_and_releases_full_claim(self):
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            code = self.gate.main(
                ["/missing/bazel", "--unlisted_opt", "query", "test",
                 "//dcfs:y"],
                directory=self.directory)
        self.assertEqual(code, 1)
        self.assertIn("use --name=value", err.getvalue())
        self.assertTrue((self.directory / "unit-1").exists())
        with self.gate.reserve(self.directory, 4):
            pass


class WaiterMutantsTest(unittest.TestCase):
    """A waiter that can miss a release or lets go of what it has fails a test.

    The tests of the wait (SlotsTest) are run against copies of the gate with
    one change each, the way a mutation run would be: each copy must fail the
    test written for what it breaks, and the unchanged gate must pass the same
    tests, so that a failure is the change's and not the harness's.
    """

    # The claim's wait, as bazel_gate.py has it: a thread per unit found
    # occupied blocks in flock on a file description of its own (_Waits).
    WAIT = "            self._flock(file.fileno(), fcntl.LOCK_EX)\n"
    TRACED_WAIT = "                    trace(actor, \"wait\", fs=["
    # A thread that got its unit hands it to the claim only while it waits.
    HAND_OVER = ("            if self._waiting:\n"
                 "                self._locked.append(file)\n")
    # The claim takes the file of a thread that got its unit.
    TAKE = "            got = stack.enter_context(self._locked[0])\n"

    RUNNER = '''
import importlib.util, sys, unittest
sys.path.insert(0, sys.argv[1])
spec = importlib.util.spec_from_file_location("gate_tests", sys.argv[2])
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
suite = unittest.defaultTestLoader.loadTestsFromNames(sys.argv[3:], module)
result = unittest.TextTestRunner(stream=sys.stdout, verbosity=2).run(suite)
sys.exit(0 if result.wasSuccessful() else 1)
'''

    @classmethod
    def run_tests(cls, replacement, names):
        """Runs the tests `names` of SlotsTest against a copy of the gate in
        which WAIT or TRACED_WAIT is replaced by `replacement` (None: the
        gate as it is): (exit status, output)."""
        source = pathlib.Path(importlib.import_module("bazel_gate").__file__)
        with tempfile.TemporaryDirectory() as directory:
            copy = pathlib.Path(directory)
            # Copies, not links: the tests put their own directory first on
            # the path, by the resolved path of the test file.
            for module in source.resolve().parent.glob("*.py"):
                shutil.copyfile(module, copy / module.name)
            # test_shards.py is in testonly/, not beside the gate, and
            # bazel_gate_test imports it.
            shutil.copy(test_shards.__file__, copy / "test_shards.py")
            if replacement is not None:
                text = (copy / "bazel_gate.py").read_text(encoding="utf-8")
                old, new = replacement
                assert text.count(old) == 1, old
                (copy / "bazel_gate.py").write_text(text.replace(old, new),
                                                    encoding="utf-8")
            # The trace of the gate is another test's
            # (//formal:trace_gate_test): a run of a mutant writes none.
            env = {key: value for key, value in os.environ.items()
                   if not key.startswith("DCFS_BAZEL_GATE_TRACE")}
            done = subprocess.run(
                [sys.executable, "-I", "-c", cls.RUNNER, str(copy),
                 str(copy / "bazel_gate_test.py"),
                 *["SlotsTest." + name for name in names]],
                env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT, text=True, check=False)
        return done.returncode, done.stdout

    @classmethod
    def setUpClass(cls):
        # The runs are independent (each has a copy of the gate and its own
        # slots directories) and each is mostly process start-up, so they
        # run together: one after the other they took 66 s of the test's
        # 60 s limit on a loaded host (F1109 follow-up). Every test reads
        # its own run's result.
        cls.runs = {}
        with concurrent.futures.ThreadPoolExecutor(
                max_workers=len(cls.CASES)) as pool:
            futures = {case: pool.submit(cls.run_tests, *case)
                       for case in cls.CASES}
            for case, future in futures.items():
                cls.runs[case] = future.result()

    def assert_fails(self, replacement, names):
        status, output = self.runs[(replacement, names)]
        self.assertNotEqual(status, 0, output)
        for name in names:
            self.assertRegex(output, r"(?m)^(FAIL|ERROR): %s " % name)

    NAMES = (
        "test_waiter_wakes_on_each_release_it_waits_for",
        "test_waiter_blocks_on_every_occupied_unit_and_takes_each_release",
        "test_third_full_invocation_waits_and_exit_releases",
        "test_waiter_takes_free_units_and_blocks_on_every_occupied",
        "test_a_release_without_a_close_wakes_the_waiter",
        "test_a_close_before_the_unlock_does_not_wake_the_waiter",
        "test_waiters_that_lost_let_go_of_the_units_they_get",
    )

    NO_RELEASE = (WAIT, "            os.read(os.pipe()[0], 1)\n")
    CLOSE_EVENT = (
        WAIT,
        "            libc = __import__(\"ctypes\").CDLL(None)\n"
        "            watch = libc.inotify_init1(0)\n"
        "            libc.inotify_add_watch(\n"
        "                watch, bytes(file.name, \"utf-8\"), 0x8)\n"
        "            os.read(watch, 4096)\n"
        "            os.close(watch)\n")
    LETS_GO_OF_UNIT = (
        TAKE, TAKE + "            self._flock(got.fileno(), fcntl.LOCK_UN)\n")
    LETS_GO_OF_ADMISSION = (
        TRACED_WAIT,
        "                    flock(admission.fileno(), fcntl.LOCK_UN)\n"
        + TRACED_WAIT)
    KEEPS_UNIT = (HAND_OVER, "            if True:\n"
                  "                self._locked.append(file)\n")
    THIRD = ("test_third_full_invocation_waits_and_exit_releases",)
    LOST = ("test_waiters_that_lost_let_go_of_the_units_they_get",)
    CASES = (
        (None, NAMES), (NO_RELEASE, NAMES), (CLOSE_EVENT, NAMES),
        (LETS_GO_OF_UNIT, NAMES), (LETS_GO_OF_ADMISSION, THIRD),
        (KEEPS_UNIT, LOST))

    def test_the_gate_as_it_is_passes_the_tests_the_mutants_fail(self):
        status, output = self.runs[(None, self.NAMES)]
        self.assertEqual(status, 0, output)

    def test_a_wait_on_a_descriptor_that_gets_no_release_fails(self):
        # The wake is an event read from a descriptor, which the release does
        # not write: the waiter would block for ever on the unit it found
        # occupied (an inotify watch that drops the event is the same). The
        # harness's read raises in the thread, and the claim raises it.
        self.assert_fails(self.NO_RELEASE, self.NAMES)

    def test_a_waiter_woken_by_a_close_event_fails(self):
        # The wait the review of 2026-10-31 read (README, "The wait"): a scan
        # on each IN_CLOSE_WRITE of the slots directory (inotify(7); 0x8 in
        # <linux/inotify.h>; 4096 bytes hold sizeof(struct inotify_event) +
        # NAME_MAX + 1), no unit kept, no unlock before close. Its next event
        # may never come, which only a timer would catch: it fails on the
        # harness's rule that a claim waits in flock and reads no descriptor
        # (SlotsTest.start).
        self.assert_fails(self.CLOSE_EVENT, self.NAMES)

    def test_a_waiter_that_lets_go_of_the_unit_it_woke_for_fails(self):
        # The claim takes the unit a thread got and lets go of it: a claim
        # that came between would take the unit the waiter waited for (the
        # release is missed).
        self.assert_fails(self.LETS_GO_OF_UNIT, self.NAMES)

    def test_a_waiter_that_lets_go_of_admission_fails(self):
        # The gate before 2026-10-31: the claim gives admission up while it
        # waits, and the claims that come after it overtake it.
        self.assert_fails(self.LETS_GO_OF_ADMISSION, self.THIRD)

    def test_a_wait_that_lost_and_keeps_its_unit_fails(self):
        # A thread that gets its unit once the claim has its weight hands it
        # over all the same, and nobody lets go of it while the claim lives:
        # the unit is held by a wait that lost.
        self.assert_fails(self.KEEPS_UNIT, self.LOST)


class CapsTest(unittest.TestCase):
    """A cap only lowers: Bazel takes the last occurrence of a flag ("When
    specified multiple times, the last instance wins", "Options" of
    https://bazel.build/docs/user-manual), so a cap the gate appends must
    not raise a value the caller set below it. Each test runs the gate with a
    fake client and reads the flags the client received."""

    FULL = ["test", "//..."]
    LIGHT = ["test", "//tools/agents:bazel_gate_test"]
    # What the gate gives a flag the caller did not set: the full cap is four
    # jobs and four CPUs, the light one two of each, both two test jobs.
    FULL_CAPS = {"jobs": "4", "cpu": "4", "test_jobs": "2"}
    LIGHT_CAPS = {"jobs": "2", "cpu": "2", "test_jobs": "2"}

    def setUp(self):
        self.gate = importlib.import_module("bazel_gate")
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = pathlib.Path(tmp.name)
        self.received = self.root / "received"
        self.client = self.root / "bazel"
        self.client.write_text(
            "#!/usr/bin/python3\nimport json, sys\n"
            "open(%r, 'w').write(json.dumps(sys.argv[1:]))\n"
            % str(self.received), encoding="utf-8")
        self.client.chmod(0o755)

    def received_flags(self, command):
        """The arguments the client was started with, for the gate run with
        `command`."""
        self.received.unlink(missing_ok=True)
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            status = self.gate.main([str(self.client)] + command,
                                    directory=self.root / "slots")
        self.assertEqual((status, err.getvalue()), (0, ""))
        return json.loads(self.received.read_text(encoding="utf-8"))

    @staticmethod
    def effective(args):
        """What Bazel makes of the capped flags in `args`: the value of the
        last occurrence of each, in `--name=value` or `--name value` form
        (`-j` for --jobs), before a `--`. The next argument of an option that
        takes one, such as `--test_arg --jobs=1`, is its value and no flag.
        Written apart from the gate."""
        found = {}
        end = args.index("--") if "--" in args else len(args)
        i = 0
        while i < end:
            name, equals, value = args[i].partition("=")
            if not equals and name in (
                    "--jobs", "-j", "--local_test_jobs", "--local_resources",
                    "--config", "--test_arg", "--test_filter",
                    "--test_tag_filters", "--test_size_filters",
                    "--test_timeout", "--define", "--copt", "--linkopt",
                    "--platforms", "--test_env", "--action_env"):
                i += 1
                value = args[i]
            if name in ("--jobs", "-j"):
                found["jobs"] = value
            elif name == "--local_test_jobs":
                found["test_jobs"] = value
            elif name == "--local_resources" and value.startswith("cpu="):
                found["cpu"] = value[len("cpu="):]
            i += 1
        return found

    def check(self, command, extra, expected, caps):
        """The client's effective values are `caps` with `expected` changed."""
        flags = self.received_flags(command[:1] + extra + command[1:])
        self.assertEqual(self.effective(flags), {**caps, **expected},
                         (extra, flags))

    def test_a_flag_the_caller_did_not_set_gets_the_cap(self):
        for command, caps in ((self.FULL, self.FULL_CAPS),
                              (self.LIGHT, self.LIGHT_CAPS)):
            with self.subTest(command=command):
                self.check(command, [], {}, caps)

    def test_a_lower_value_is_kept(self):
        for extra, expected in (
                (["--local_test_jobs=1"], {"test_jobs": "1"}),
                (["--jobs=2"], {"jobs": "2"}),
                (["--jobs=1"], {"jobs": "1"}),
                (["--local_resources=cpu=2"], {"cpu": "2"}),
                (["--local_resources=cpu=1.5"], {"cpu": "1.5"}),
                (["--jobs=3", "--local_resources=cpu=3",
                  "--local_test_jobs=1"],
                 {"jobs": "3", "cpu": "3", "test_jobs": "1"})):
            with self.subTest(extra=extra):
                self.check(self.FULL, extra, expected, self.FULL_CAPS)

    def test_a_lower_value_is_kept_under_the_light_cap(self):
        for extra, expected in (
                (["--jobs=1"], {"jobs": "1"}),
                (["--local_resources=cpu=1"], {"cpu": "1"}),
                (["--local_test_jobs=1"], {"test_jobs": "1"})):
            with self.subTest(extra=extra):
                self.check(self.LIGHT, extra, expected, self.LIGHT_CAPS)

    def test_an_equal_or_higher_value_is_lowered_to_the_cap(self):
        for extra in (["--jobs=4"], ["--jobs=99"], ["--jobs=5000"],
                      ["--local_resources=cpu=4"],
                      ["--local_resources=cpu=4.5"],
                      ["--local_resources=cpu=64"],
                      ["--local_test_jobs=2"], ["--local_test_jobs=8"]):
            with self.subTest(extra=extra):
                self.check(self.FULL, extra, {}, self.FULL_CAPS)
        self.check(self.LIGHT, ["--jobs=3", "--local_resources=cpu=3"], {},
                   self.LIGHT_CAPS)

    def test_zero_is_not_a_lower_value(self):
        # `--local_test_jobs=0` leaves the number of test jobs to the local
        # resources (reference: "0 means local resources will limit the
        # number of local test jobs"), so it is no cap on them.
        for extra in (["--local_test_jobs=0"], ["--jobs=0"],
                      ["--local_resources=cpu=0"]):
            with self.subTest(extra=extra):
                self.check(self.FULL, extra, {}, self.FULL_CAPS)

    def test_an_expression_cannot_be_compared_so_the_cap_applies(self):
        # Bazel accepts "auto", HOST_CPUS and HOST_RAM, optionally followed
        # by [-|*]<float>, for --jobs, --local_test_jobs and
        # --local_resources, per
        # https://bazel.build/reference/command-line-reference
        # The gate cannot know what they come to, so the cap applies.
        for extra in (["--jobs=auto"], ["--jobs=HOST_CPUS*0.5"],
                      ["--jobs=HOST_CPUS-7"],
                      ["--local_resources=cpu=HOST_CPUS"],
                      ["--local_resources=cpu=HOST_CPUS*.25"],
                      ["--local_resources=cpu=auto"],
                      ["--local_test_jobs=HOST_CPUS*.1"],
                      ["--local_test_jobs=auto"],
                      ["--jobs=-1"], ["--jobs="], ["--jobs=1e0"],
                      ["--jobs=١"]):
            with self.subTest(extra=extra):
                self.check(self.FULL, extra, {}, self.FULL_CAPS)

    def test_the_last_of_a_repeated_flag_is_the_one_compared(self):
        for extra, expected in (
                (["--jobs=2", "--jobs=8"], {}),
                (["--jobs=8", "--jobs=2"], {"jobs": "2"}),
                (["--jobs=1", "--jobs=auto"], {}),
                (["--jobs=auto", "--jobs=3"], {"jobs": "3"}),
                (["--local_test_jobs=1", "--local_test_jobs=5"], {}),
                (["--local_test_jobs=5", "--local_test_jobs=1"],
                 {"test_jobs": "1"}),
                (["--local_resources=cpu=2", "--local_resources=cpu=9"], {}),
                (["--local_resources=cpu=9", "--local_resources=cpu=2"],
                 {"cpu": "2"}),
                (["--jobs=2", "-j", "8"], {}),
                (["--jobs=8", "-j", "2"], {"jobs": "2"})):
            with self.subTest(extra=extra):
                self.check(self.FULL, extra, expected, self.FULL_CAPS)

    def test_only_the_cpu_of_local_resources_is_compared(self):
        for extra, expected in (
                (["--local_resources=memory=1000"], {}),
                (["--local_resources=memory=HOST_RAM*.5"], {}),
                (["--local_resources=cpu=2",
                  "--local_resources=memory=1000"], {"cpu": "2"}),
                (["--local_resources=memory=1",
                  "--local_resources=cpu=2"], {"cpu": "2"})):
            with self.subTest(extra=extra):
                self.check(self.FULL, extra, expected, self.FULL_CAPS)

    def test_a_flag_and_its_value_as_two_arguments(self):
        for extra, expected in (
                (["--jobs", "2"], {"jobs": "2"}),
                (["-j", "2"], {"jobs": "2"}),
                (["--jobs", "9"], {}),
                (["-j", "9"], {}),
                (["--local_test_jobs", "1"], {"test_jobs": "1"}),
                (["--local_test_jobs", "9"], {}),
                (["--local_resources", "cpu=2"], {"cpu": "2"}),
                (["--local_resources", "cpu=9"], {}),
                (["--jobs", "auto"], {})):
            with self.subTest(extra=extra):
                self.check(self.FULL, extra, expected, self.FULL_CAPS)

    def test_the_value_of_another_flag_is_not_a_flag(self):
        # `--test_arg --jobs=1` hands --jobs=1 to the test, not to Bazel.
        for extra in (["--test_arg", "--jobs=1"], ["--test_arg=--jobs=1"],
                      ["--test_env", "--local_test_jobs=1"],
                      ["--define", "--local_resources=cpu=1"]):
            with self.subTest(extra=extra):
                self.check(self.FULL, extra, {}, self.FULL_CAPS)

    def test_startup_options_and_server_mode_are_left_alone(self):
        flags = self.received_flags(
            ["--nobatch", "--output_base=" + str(self.root / "base"),
             "test", "--jobs=1", "//..."])
        self.assertEqual(flags[:3], [
            "--nobatch", "--output_base=" + str(self.root / "base"), "test"])
        self.assertEqual(self.effective(flags), {
            **self.FULL_CAPS, "jobs": "1"})

    def test_arguments_after_the_program_boundary_are_not_flags(self):
        args = ["run", "//tools:x", "--", "--jobs=1", "--local_test_jobs=1",
                "--local_resources=cpu=1"]
        capped = self.gate.capped_args(args, 2)
        self.assertEqual(capped[capped.index("--"):], args[args.index("--"):])
        self.assertEqual(self.effective(capped), self.FULL_CAPS)
        # A flag before the boundary still counts; one after it does not.
        capped = self.gate.capped_args(
            ["run", "--jobs=1", "//tools:x", "--", "--jobs=9"], 2)
        self.assertEqual(self.effective(capped)["jobs"], "1")


class NoSwitchTest(unittest.TestCase):
    """No environment variable turns the gate off (russ, F214, "no escape
    hatch"): a heavy command takes its units whatever the environment says.
    The gate has no switch to set; the model's cell known_bugs/gate_disabled
    (formal/README.md) is the record of what the old one did."""

    # DCFS_BAZEL_GATE as the old switch read it, and names a switch might
    # plausibly have. None of them may change what the gate does.
    SWITCHES = (
        {},
        {"DCFS_BAZEL_GATE": "1"},
        {"DCFS_BAZEL_GATE": "0"},
        {"DCFS_BAZEL_GATE": ""},
        {"DCFS_BAZEL_GATE": "off"},
        {"DCFS_BAZEL_GATE": "false"},
        {"DCFS_BAZEL_GATE_DISABLED": "1"},
        {"DCFS_BAZEL_GATE_OFF": "1"},
        {"DCFS_BAZEL_GATE_DISABLE": "1"},
        {"DCFS_NO_BAZEL_GATE": "1"},
        {"DCFS_NO_GATE": "1"},
        {"DCFS_GATE": "0"},
        {"BAZEL_GATE": "0"},
        {"BAZEL_GATE_DISABLED": "1"},
        {"BAZEL_NO_GATE": "1"},
        {"NO_BAZEL_GATE": "1"},
        {"SKIP_BAZEL_GATE": "1"},
        {"CI": "1", "DCFS_CI": "1"},
    )

    # The client reports how many of the gate's units it finds held, from a
    # lock it tries and lets go of (a held unit refuses LOCK_NB).
    CLIENT = '''#!/usr/bin/python3
import fcntl, os, sys
held = 0
for index in range(4):
    try:
        lock = open(os.path.join(os.environ["SLOTS"], "unit-%d" % index), "a")
    except OSError:
        continue
    with lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            held += 1
with open(os.environ["REPORT"], "w") as report:
    report.write("%d\\n" % held)
'''

    GATE_MAIN = '''
import pathlib, sys
sys.path.insert(0, sys.argv[1])
import bazel_gate
sys.exit(bazel_gate.main(sys.argv[3:], pathlib.Path(sys.argv[2])))
'''

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = pathlib.Path(tmp.name)
        self.slots = self.root / "slots"
        self.client = self.root / "bazel"
        self.client.write_text(self.CLIENT, encoding="utf-8")
        self.client.chmod(0o755)
        self.gate = importlib.import_module("bazel_gate")

    def run_gate(self, switch):
        report = self.root / "report"
        trace = self.root / "trace"
        for path in (report, trace):
            path.unlink(missing_ok=True)
        environ = {"PATH": os.environ["PATH"], "HOME": str(self.root),
                   "SLOTS": str(self.slots), "REPORT": str(report),
                   self.gate.TRACE_ENV: str(trace), **switch}
        done = subprocess.run(
            [sys.executable, "-I", "-c", self.GATE_MAIN,
             str(pathlib.Path(self.gate.__file__).parent), str(self.slots),
             str(self.client), "test", "//dcfs:all"],
            env=environ, capture_output=True, text=True, check=False)
        self.assertEqual(done.returncode, 0, done.stderr)
        events = []
        if trace.exists():
            events = [json.loads(line)
                      for line in trace.read_text(encoding="utf-8").split("\n")
                      if line]
        return int(report.read_text(encoding="utf-8")), events

    def test_a_heavy_command_takes_its_units_whatever_the_environment_says(
            self):
        for switch in self.SWITCHES:
            with self.subTest(switch=switch):
                held, events = self.run_gate(switch)
                self.assertEqual(held, self.gate.FULL)
                self.assertEqual(
                    [e["w"] for e in events if e["ev"] == "begin"],
                    [self.gate.FULL])

    def test_every_switch_at_once_does_not_turn_the_gate_off(self):
        everything = {}
        for switch in self.SWITCHES:
            everything.update(switch)
        for value in ("0", "", "1"):
            with self.subTest(value=value):
                held, _ = self.run_gate({name: value for name in everything})
                self.assertEqual(held, self.gate.FULL)


class ExecLoopTest(unittest.TestCase):
    """The `bazel` the gate would run must not be a wrapper of the gate: a
    shim named `bazel` first on PATH, whose script runs the gate, made two
    processes exec each other with no Bazel ever started (the cost note,
    "Mistake of mine")."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = pathlib.Path(tmp.name)
        self.bin = self.root / "bin"
        self.bin.mkdir()
        # The gate and its module, as copies that are executable (the file in
        # the repository is not, and a symlink to it could not run at all).
        source = pathlib.Path(bash_guard.bazel_gate.__file__).resolve().parent
        self.gate_dir = self.root / "gate"
        self.gate_dir.mkdir()
        for name in ("bazel_gate.py", "gate_queue.py", "premerge.py",
                     "test_graph.py"):
            copy = self.gate_dir / name
            shutil.copy(source / name, copy)
            copy.chmod(0o755)
        self.gate_file = self.gate_dir / "bazel_gate.py"
        self.args_file = self.root / "args"

    def install(self, name, text, executable=True):
        path = self.bin / name
        path.write_text(text, encoding="utf-8")
        path.chmod(0o755 if executable else 0o644)
        return path

    def run_gate(self, args, path=None):
        environ = {"PATH": str(self.bin) if path is None else path,
                   "HOME": str(self.root), "ARGS": str(self.args_file)}
        # A loop never ends: the timeout turns it into a failure, not a hang.
        # A refusal or a fake bazel takes well under a second.
        try:
            return subprocess.run(
                [sys.executable, "-I", str(self.gate_file)] + args,
                cwd=self.root, env=environ, capture_output=True, text=True,
                check=False, timeout=5)
        except subprocess.TimeoutExpired:
            self.fail("the gate did not end in 5 s: it loops through %s" %
                      args[0])

    def shim_text(self):
        return '#!/bin/sh\nexec %s -I %s bazel "$@"\n' % (
            sys.executable, self.gate_file)

    def test_a_shim_named_bazel_that_runs_the_gate_is_refused(self):
        shim = self.install("bazel", self.shim_text())

        done = self.run_gate(["bazel", "test", "//x"])

        self.assertNotEqual(done.returncode, 0)
        self.assertIn(str(shim), done.stderr)
        self.assertIn("bazel_gate", done.stderr)

    def test_the_implicit_executable_is_checked_too(self):
        shim = self.install("bazel", self.shim_text())

        done = self.run_gate(["test", "//x"])

        self.assertNotEqual(done.returncode, 0)
        self.assertIn(str(shim), done.stderr)

    def test_a_link_to_the_gate_itself_is_refused(self):
        link = self.bin / "bazel"
        link.symlink_to(self.gate_file)
        done = self.run_gate(["bazel", "test", "//x"])

        self.assertNotEqual(done.returncode, 0)
        self.assertIn(str(link), done.stderr)

    def test_a_copy_of_the_gate_named_bazel_is_refused(self):
        copy = self.install(
            "bazel", self.gate_file.read_text(encoding="utf-8"))

        done = self.run_gate(["bazel", "test", "//x"])

        self.assertNotEqual(done.returncode, 0)
        self.assertIn(str(copy), done.stderr)

    def test_a_shim_given_by_path_is_refused(self):
        shim = self.install("bazel", self.shim_text())

        done = self.run_gate([str(shim), "test", "//x"], path="/nonexistent")

        self.assertNotEqual(done.returncode, 0)
        self.assertIn(str(shim), done.stderr)

    def test_an_ordinary_bazel_on_path_still_runs(self):
        self.install("bazel", '#!/bin/sh\nprintf "%s\\n" "$@" >| "$ARGS"\n')

        done = self.run_gate(["bazel", "query", "//x"])

        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(
            self.args_file.read_text(encoding="utf-8").split(),
            ["query", "//x"])

    def test_a_script_that_does_not_name_the_gate_runs(self):
        # Another wrapper is none of the gate's business: only a loop is.
        self.install("bazel", '#!/bin/sh\n# a bazelisk shim\n'
                     'printf "%s\\n" "$@" >| "$ARGS"\n')

        done = self.run_gate(["bazel", "version"])

        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertEqual(
            self.args_file.read_text(encoding="utf-8").split(), ["version"])


# Sharding keeps each shard's time (about 100 subprocess tests, F1109) inside
# the limit without raising it.
class LandingLaneTest(unittest.TestCase):
    """A landing (LANDING_ENV, set by tools/history_gate.sh) takes the
    landing lock and no unit."""

    def setUp(self):
        self.gate = importlib.import_module("bazel_gate")
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.directory = pathlib.Path(tmp.name) / "slots"
        self.directory.mkdir()
        self.enterContext(mock.patch.dict(
            os.environ, {self.gate.LANDING_ENV: "1"}))
        os.environ.pop(self.gate.TRACE_ENV, None)
        os.environ.pop(self.gate.CLAIM_ENV, None)

    def hold_every_unit(self):
        for unit in range(self.gate.UNITS):
            lock = open(self.directory / ("unit-%d" % unit), "a",
                        encoding="utf-8")
            self.addCleanup(lock.close)
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)

    def test_a_landing_runs_while_every_unit_is_held(self):
        self.hold_every_unit()
        # A full-weight command: without the lane it would wait for units.
        with mock.patch.object(self.gate.subprocess, "Popen") as popen:
            popen.return_value.__enter__.return_value.wait.return_value = 0
            status = self.gate.main(
                ["bazel", "test", "//dcfs/..."], directory=self.directory)
        self.assertEqual(status, 0)
        self.assertTrue(popen.called)

    def probe(self, n):
        lock = open(self.directory / ("landing-%d" % n), "a",
                    encoding="utf-8")
        self.addCleanup(lock.close)
        return lock

    def free(self, lock):
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            return False
        fcntl.flock(lock, fcntl.LOCK_UN)
        return True

    def test_two_landings_run_at_once_each_on_a_lock_of_its_own(self):
        first, second = self.probe(0), self.probe(1)
        with self.gate.landing_lane(self.directory):
            self.assertFalse(self.free(first))
            self.assertTrue(self.free(second))
            with self.gate.landing_lane(self.directory):
                self.assertFalse(self.free(first))
                self.assertFalse(self.free(second))
            self.assertTrue(self.free(second))
        self.assertTrue(self.free(first))

    def test_a_landing_command_that_runs_nothing_here_takes_no_lock(self):
        first, second = self.probe(0), self.probe(1)
        with self.gate.landing_lane(self.directory, 0):
            self.assertTrue(self.free(first))
            self.assertTrue(self.free(second))
        # Through main: a remote selection with no local test, both locks
        # held by others, starts at once.
        fcntl.flock(first, fcntl.LOCK_EX | fcntl.LOCK_NB)
        fcntl.flock(second, fcntl.LOCK_EX | fcntl.LOCK_NB)
        with mock.patch.object(self.gate, "selection_runs_locally",
                               return_value=False), \
                mock.patch.object(self.gate.subprocess, "Popen") as popen:
            popen.return_value.__enter__.return_value.wait.return_value = 0
            status = self.gate.main(
                ["bazel", "test", "--config=remote", "//dcfs/..."],
                directory=self.directory)
        self.assertEqual(status, 0)
        self.assertTrue(popen.called)


load_tests = test_shards.load_tests


if __name__ == "__main__":
    unittest.main()
