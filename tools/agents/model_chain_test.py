# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for model_chain.py (plan step 25.85)."""

import argparse
import contextlib
import datetime
import io
import json
import os
import sys
import tempfile
import tomllib
import unittest
from unittest import mock

import api_credit
import cloudflare_meter
import codex_meter
import foreman
import model_chain
import opencode_go

TESTDATA = os.path.join(os.path.dirname(os.path.abspath(__file__)), "testdata")
EXAMPLE = os.path.join(TESTDATA, "model_chains.example.toml")

NOW = datetime.datetime(2026, 10, 21, 12, 0, tzinfo=datetime.timezone.utc)

CHAINS = """\
[providers]
free-host = "free"
local-server = "local"

[dcfs-implementer]
models = ["pa/mid#medium", "pb/large#medium", "pa/big#medium"]

[dcfs-protocol]
models = ["pa/big#high", "pb/large#high"]

[dcfs-reviewer]
models = ["pa/big#high", "pb/large#high"]
non_deciding = ["free-host/free-model"]

[survey]
models = ["local-server/local#medium", "pb/small#medium"]
"""


GO_CHAINS = """\
[dcfs-implementer]
models = ["opencode-go/glm#high", "opencode-go/kimi#high", "pb/large#medium"]
"""

SOL_CHAINS = """\
[dcfs-implementer]
models = ["openai/gpt-6.1-sol", "opencode-go/glm#high", "pb/large#medium"]
"""

# The two reserved routes of foreman: agy/MODEL and max/MODEL[#EFFORT]; any
# other provider is an OpenCode provider.
ROUTE_CHAINS = """\
[dcfs-implementer]
models = [
  "agy/gemini-3.8-flash-high",
  "max/claude-haiku-5-5#low",
  "pc/claude-haiku-5-5#low",
]
"""


def read_testdata(name):
    with open(os.path.join(TESTDATA, name), encoding="utf-8") as f:
        return f.read()


class RoutingConfigTest(unittest.TestCase):

    def test_empty_flag_values_in_both_forms_before_the_separator(self):
        names = ("--review-model",)
        for argv in (["--review-model", ""], ["--review-model="],
                     ["--review-model"], ["--review-model", "--"],
                     ["--review-model", "  "], ["--review-model=  "]):
            with self.subTest(argv=argv):
                self.assertTrue(model_chain.flag_present_empty(argv, names))
        for argv in ([], ["--", "--review-model="],
                     ["--review-model", "haiku"],
                     ["--review-model=haiku"], ["--model="]):
            with self.subTest(argv=argv):
                self.assertFalse(model_chain.flag_present_empty(argv, names))

    def test_flag_values_stops_at_the_first_separator(self):
        self.assertEqual(model_chain.flag_values(
            ["--model", "real/m", "--model=other/m", "--",
             "--model", "positional/m", "--", "--model=last/m"],
            ("--model",)), ["real/m", "other/m"])
        self.assertEqual(model_chain.flag_values(
            ["--model", "--", "positional/m"], ("--model",)), [])

    def test_the_seed_rules_chain_is_opus(self):
        chains = model_chain.load_chains(
            model_chain.config_seed("model_chains.toml"))
        self.assertEqual(chains.roles["dcfs-rules-reviewer"].models,
                         ("max/claude-opus-5-5#medium",))

    def test_empty_home_show_uses_checked_in_seed(self):
        with tempfile.TemporaryDirectory() as home:
            out, err = io.StringIO(), io.StringIO()
            code = model_chain.main(
                ["show"], stdout=out, stderr=err, environ={"HOME": home})
            self.assertEqual(code, 0, err.getvalue())
            self.assertIn("nvidia/z-ai/glm-5.3-flash", out.getvalue())
            self.assertNotIn("(no chain)", out.getvalue())

    def test_seed_merge_preserves_keys_and_allows_missing_overlay(self):
        with tempfile.TemporaryDirectory() as root:
            seed = os.path.join(root, "seed.toml")
            local = os.path.join(root, "local.toml")
            with open(seed, "w", encoding="utf-8") as f:
                f.write('[role]\na = 1\nb = 2\n')
            self.assertEqual(
                model_chain.load_config(seed, local, default=local),
                {"role": {"a": 1, "b": 2}})
            with open(local, "w", encoding="utf-8") as f:
                f.write('[role]\na = 3\nc = 4\n')
            self.assertEqual(model_chain.load_config(seed, local),
                             {"role": {"a": 3, "b": 2, "c": 4}})

    def test_local_models_without_tiers_drop_the_seeds_tiers(self):
        self.assertEqual(model_chain.merge_config(
            {"role": {"models": ["a", "b"], "tiers": [0, 1],
                      "tier_penalty": 1.0, "non_deciding": ["b"], "k": 1}},
            {"role": {"models": ["c"]}}),
                         {"role": {"models": ["c"], "k": 1}})
        # The local file's own non_deciding and tier_penalty stay: only the
        # seed's go.
        self.assertEqual(model_chain.merge_config(
            {"role": {"models": ["a", "b"], "tiers": [0, 1],
                      "tier_penalty": 1.0, "non_deciding": ["b"]}},
            {"role": {"models": ["c"], "non_deciding": ["c"]}}),
                         {"role": {"models": ["c"], "non_deciding": ["c"]}})
        self.assertEqual(model_chain.merge_config(
            {"role": {"models": ["a", "b"], "tiers": [0, 1],
                      "tier_penalty": 1.0, "non_deciding": ["b"]}},
            {"role": {"models": ["c"], "tier_penalty": 2.0}}),
                         {"role": {"models": ["c"], "tier_penalty": 2.0}})
        self.assertEqual(model_chain.merge_config(
            {"role": {"models": ["a", "b"], "tiers": [0, 1]}},
            {"role": {"models": ["c"], "tiers": [2]}}),
                         {"role": {"models": ["c"], "tiers": [2]}})

    def test_a_missing_explicit_overlay_is_an_error(self):
        with tempfile.TemporaryDirectory() as root:
            seed = os.path.join(root, "seed.toml")
            with open(seed, "w", encoding="utf-8") as f:
                f.write("a = 1\n")
            typo = os.path.join(root, "typo.toml")
            with self.assertRaises(FileNotFoundError):
                model_chain.load_config(seed, typo)
            with self.assertRaises(FileNotFoundError):
                model_chain.load_config(
                    seed, typo, default=os.path.join(root, "other.toml"))

    def test_a_typoed_chains_flag_is_an_error_not_the_seed(self):
        with tempfile.TemporaryDirectory() as home:
            out, err = io.StringIO(), io.StringIO()
            code = model_chain.main(
                ["--chains", os.path.join(home, "typo.toml"), "show"],
                stdout=out, stderr=err, environ={"HOME": home})
            self.assertEqual(code, 2)
            self.assertIn("typo.toml", err.getvalue())

    def test_missing_seed_names_its_path(self):
        with tempfile.TemporaryDirectory() as root:
            seed = os.path.join(root, "missing-seed.toml")
            with self.assertRaisesRegex(OSError, "missing-seed.toml"):
                model_chain.load_config(seed, os.path.join(root, "local"))

    def test_local_provider_wins_without_losing_seed_roles(self):
        with tempfile.TemporaryDirectory() as home:
            path = model_chain.chains_path(None, {"HOME": home})
            os.makedirs(os.path.dirname(path))
            with open(path, "w", encoding="utf-8") as f:
                f.write('[providers]\nopencode = "paid"\n')
            chains = model_chain.load_chains(path)
            self.assertEqual(chains.providers["opencode"], "paid")
            self.assertEqual(chains.providers["nvidia"], "free")
            self.assertEqual(set(chains.roles), set(model_chain.ROLES))

    def test_lists_replace_and_type_changes_are_not_merged(self):
        self.assertEqual(model_chain.merge_config(
            {"models": ["a", "b"], "table": {"a": 1}, "value": 1},
            {"models": [], "table": "local", "value": {"b": 2}}),
                         {"models": [], "table": "local",
                          "value": {"b": 2}})

    def test_malformed_overlay_is_not_treated_as_missing(self):
        with tempfile.TemporaryDirectory() as root:
            local = os.path.join(root, "local.toml")
            with open(local, "w", encoding="utf-8") as f:
                f.write("[broken")
            with self.assertRaises(ValueError):
                model_chain.load_config(
                    model_chain.config_seed("model_chains.toml"), local)


class ModelChainTest(unittest.TestCase):

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = tmp.name
        seed_file = tempfile.NamedTemporaryFile()
        self.addCleanup(seed_file.close)
        seed = seed_file.name
        # The seed's location is anchored to __file__, not the caller's HOME.
        patch = mock.patch.object(model_chain, "config_seed", return_value=seed)
        patch.start()
        self.addCleanup(patch.stop)
        self.state = os.path.join(self.dir, "state.json")
        self.now = NOW
        self.chains = self.write_chains(CHAINS)
        # The Go meter reader: None reads the real one from `environ`.
        self.go_meter = None
        # The ChatGPT Plus meter reader: None leaves main to read the real
        # one, which no test reaches (no test names an openai entry then).
        self.codex_meter = None
        # The Workers AI meter reader: None leaves main to read the real
        # one, whose config is under `environ`'s HOME, which tests leave
        # empty, so it gives no reading.
        self.cloudflare_meter = None

    def write_chains(self, text):
        path = os.path.join(self.dir, "chains.toml")
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)
        return path

    def write_state(self, text):
        with open(self.state, "w", encoding="utf-8") as f:
            f.write(text)

    def run_tool(self, *args, chains=None, environ=None):
        out, err = io.StringIO(), io.StringIO()
        code = model_chain.main(
            ["--chains", chains or self.chains, "--state", self.state, *args],
            stdout=out,
            stderr=err,
            clock=lambda: self.now,
            environ=environ or {},
            go_meter=self.go_meter,
            **({} if self.codex_meter is None
               else {"codex_meter": self.codex_meter}),
            **({} if self.cloudflare_meter is None
               else {"cloudflare_meter": self.cloudflare_meter}),
        )
        return code, out.getvalue(), err.getvalue()

    def mark(self, target, until="cleared", reason="test"):
        code, _, _ = self.run_tool(
            "exhausted", target, "--until", until, "--reason", reason
        )
        self.assertEqual(code, 0)

    def pick(self, role):
        return self.run_tool("pick", role)

    # pick

    def test_pick_first_when_all_available(self):
        code, out, err = self.pick("dcfs-implementer")
        self.assertEqual((code, out, err), (0, "pa/mid#medium\n", ""))

    def test_pick_only_among_the_entries_it_is_given(self):
        code, out, err = self.run_tool(
            "pick", "dcfs-implementer", "--only", "pb/large#medium",
            "--only", "pa/big#medium")
        self.assertEqual((code, out, err), (0, "pb/large#medium\n", ""))

    def test_pick_refuses_an_only_that_is_no_entry_of_the_chain(self):
        code, out, err = self.run_tool(
            "pick", "dcfs-implementer", "--only", "pz/none")
        self.assertEqual((code, out), (2, ""))
        self.assertEqual(
            err, "pick: --only pz/none is no entry of the chain of "
            "dcfs-implementer\n")

    def test_pick_skips_exhausted_model(self):
        self.mark("pa/mid#medium", "2026-10-22T00:00:00Z")
        code, out, _ = self.pick("dcfs-implementer")
        self.assertEqual((code, out), (0, "pb/large#medium\n"))

    def test_pick_says_on_stderr_what_it_skipped(self):
        self.mark("pa/mid#medium", "cleared", "grant spent")
        self.mark("pb", "+1h", "429")
        code, out, err = self.pick("dcfs-implementer")
        self.assertEqual((code, out), (0, "pa/big#medium\n"))
        self.assertEqual(
            err,
            "pick: skipped pa/mid#medium (pa/mid#medium until cleared "
            "(grant spent)); pb/large#medium (pb until "
            "2026-10-21T13:00:00Z (429))\n",
        )

    def test_provider_mark_covers_all_its_models(self):
        self.mark("pa", "cleared", "credit")
        code, out, _ = self.pick("dcfs-implementer")
        self.assertEqual((code, out), (0, "pb/large#medium\n"))

    def test_model_mark_covers_every_variant(self):
        self.mark("pa/mid")
        code, out, _ = self.pick("dcfs-implementer")
        self.assertEqual((code, out), (0, "pb/large#medium\n"))

    def test_a_claude_mark_is_its_logins_alone(self):
        # F1409: the first login's weekly limit marked `max`, and closed
        # every Claude job of the second login too.
        second = "/home/u/.claude-2"
        first = model_chain.Availability(self.state)
        first.mark("max", None, "weekly limit")

        there = model_chain.Availability(self.state, second)
        self.assertIsNone(there.blocking("max/opus", self.now))
        self.assertIsNotNone(model_chain.Availability(
            self.state, "~/.claude").blocking("max/opus", self.now))

        there.mark("max/opus", None, "its own limit")
        self.assertIsNotNone(model_chain.Availability(
            self.state, second).blocking("max/opus#high", self.now))
        self.assertIsNone(model_chain.Availability(
            self.state, "/home/u/.claude-3").blocking("max/sonnet", self.now))

    def test_a_mark_of_another_provider_covers_every_login(self):
        model_chain.Availability(self.state).mark("pa", None, "credit")

        there = model_chain.Availability(self.state, "/home/u/.claude-2")

        self.assertIsNotNone(there.blocking("pa/mid", self.now))

    def test_from_error_marks_the_login_the_job_ran_under(self):
        second = {"CLAUDE_CONFIG_DIR": "/home/u/.claude-2"}

        code, out, _ = self.run_tool(
            "from-error", "--model", "max/opus", "HTTP 429", environ=second)

        self.assertEqual(code, 0, out)
        self.assertIsNone(model_chain.Availability(self.state).blocking(
            "max/opus", self.now))
        self.assertIsNotNone(model_chain.Availability(
            self.state, "/home/u/.claude-2").blocking("max/opus", self.now))
        # clear names the mark the same way.
        code, out, _ = self.run_tool("clear", "max/opus", environ=second)
        self.assertEqual((code, out), (0, "cleared max/opus\n"))

    def test_exhausted_marks_the_login_it_is_run_under(self):
        second = {"CLAUDE_CONFIG_DIR": "/home/u/.claude-2"}

        code, out, err = self.run_tool(
            "exhausted", "max", "--until", "cleared", "--reason", "weekly",
            environ=second)

        self.assertEqual((code, err), (0, ""))
        self.assertIn("marked max@login:/home/u/.claude-2", out)
        self.assertIsNone(model_chain.Availability(self.state).blocking(
            "max/opus", self.now))

    def test_a_non_deciding_mark_is_kept_under_its_login_too(self):
        second = {"CLAUDE_CONFIG_DIR": "/home/u/.claude-2"}

        code, out, err = self.run_tool(
            "exhausted", "max", "--non-deciding-only", "--until", "cleared",
            "--reason", "reserve", environ=second)

        self.assertEqual((code, err), (0, ""))
        self.assertIn(
            "marked max@non-deciding@login:/home/u/.claude-2", out)
        # The default login's jobs are not covered by it.
        self.assertIsNone(model_chain.Availability(self.state).blocking(
            "max/opus", self.now, deciding=False))
        self.assertIsNotNone(model_chain.Availability(
            self.state, "/home/u/.claude-2").blocking(
                "max/opus", self.now, deciding=False))

    def test_expired_mark_no_longer_counts(self):
        self.mark("pa", "2026-10-21T13:00:00Z")
        self.assertEqual(self.pick("dcfs-implementer")[1], "pb/large#medium\n")
        self.now = NOW + datetime.timedelta(hours=1)
        self.assertEqual(self.pick("dcfs-implementer")[1], "pa/mid#medium\n")

    def test_clear_unmarks(self):
        self.mark("pa")
        code, out, _ = self.run_tool("clear", "pa")
        self.assertEqual((code, out), (0, "cleared pa\n"))
        self.assertEqual(self.pick("dcfs-implementer")[1], "pa/mid#medium\n")

    def test_clear_of_an_unmarked_target_says_so(self):
        code, out, _ = self.run_tool("clear", "pa")
        self.assertEqual((code, out), (0, "pa was not marked\n"))

    def test_whole_chain_exhausted_gives_distinct_exit(self):
        self.mark("pa", "cleared", "gone")
        self.mark("pb", "cleared", "also gone")
        code, out, err = self.pick("dcfs-protocol")
        self.assertEqual(code, model_chain.EXIT_EXHAUSTED)
        self.assertEqual(out, "")
        self.assertIn("role dcfs-protocol", err)
        self.assertIn("pa/big#high (pa until cleared (gone))", err)
        self.assertIn("pb/large#high (pb until cleared (also gone))", err)
        self.assertIn("do not substitute a weaker model", err)

    def test_exit_codes_are_distinct(self):
        codes = {
            model_chain.EXIT_OK,
            model_chain.EXIT_ERROR,
            model_chain.EXIT_EXHAUSTED,
            model_chain.EXIT_NOTHING_MARKED,
        }
        self.assertEqual(len(codes), 4)
        self.assertEqual(
            (model_chain.EXIT_ERROR, model_chain.EXIT_EXHAUSTED), (2, 3)
        )
        self.assertEqual(model_chain.EXIT_NOTHING_MARKED, 4)

    def test_non_deciding_extras_listed_only_when_available(self):
        code, out, _ = self.pick("dcfs-reviewer")
        self.assertEqual(code, 0)
        self.assertEqual(
            out.splitlines(),
            ["pa/big#high", "non-deciding free-host/free-model"],
        )
        self.mark("free-host", "next-utc-midnight", "free cap")
        self.assertEqual(self.pick("dcfs-reviewer")[1], "pa/big#high\n")

    def test_local_provider_mark_still_honoured(self):
        self.mark("local-server", "cleared", "server down")
        self.assertEqual(self.pick("survey")[1], "pb/small#medium\n")

    def test_unknown_role_is_usage_error(self):
        code, _, err = self.pick("dcfs-nonsense")
        self.assertEqual(code, 2)
        self.assertIn("dcfs-nonsense", err)

    def test_research_roles_take_chains_and_pick(self):
        # A fact-checker's chain is of another model family than the
        # researcher's (docs/rules/process/research-notes-fact-checked.md),
        # so the two roles are separate chains.
        chains = self.write_chains(
            '[dcfs-researcher]\nmodels = ["pa/big#high"]\n\n'
            '[dcfs-fact-checker]\nmodels = ["pb/large#high"]\n'
        )
        for role, want in (
            ("dcfs-researcher", "pa/big#high\n"),
            ("dcfs-fact-checker", "pb/large#high\n"),
        ):
            with self.subTest(role=role):
                self.assertIn(role, model_chain.ROLES)
                code, out, err = self.run_tool("pick", role, chains=chains)
                self.assertEqual((code, out, err), (0, want, ""))

    def test_show_lists_the_research_roles(self):
        code, out, _ = self.run_tool("show")
        self.assertEqual(code, 0)
        self.assertIn("dcfs-researcher:\n  (no chain)\n", out)
        self.assertIn("dcfs-fact-checker:\n  (no chain)\n", out)

    def test_role_without_chain_is_error(self):
        code, _, err = self.pick("clerk")
        self.assertEqual(code, 2)
        self.assertIn("no chain for role clerk", err)

    def test_missing_command_is_usage_error(self):
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(model_chain.main([]), 2)

    # exhausted and its --until

    def test_next_utc_midnight(self):
        self.mark("free-host", "next-utc-midnight", "cap")
        self.assertIn("until 2026-10-22T00:00:00Z", self.run_tool("show")[1])

    def test_relative_until(self):
        for text, expected in (
            ("+30m", "2026-10-21T12:30:00Z"),
            ("+2h", "2026-10-21T14:00:00Z"),
            ("+3d", "2026-10-24T12:00:00Z"),
        ):
            with self.subTest(text=text):
                code, out, _ = self.run_tool(
                    "exhausted", "pa", "--until", text, "--reason", "r"
                )
                self.assertEqual(code, 0)
                self.assertIn("until " + expected, out)

    def test_bad_until_is_usage_error(self):
        code, _, err = self.run_tool(
            "exhausted", "pa", "--until", "tomorrow", "--reason", "r"
        )
        self.assertEqual(code, 2)
        self.assertIn("--until: not a time: 'tomorrow'", err)
        self.assertFalse(os.path.exists(self.state))

    def test_until_too_far_away_is_usage_error(self):
        code, _, err = self.run_tool(
            "exhausted", "pa", "--until", "+99999999999d", "--reason", "r"
        )
        self.assertEqual(code, 2)
        self.assertIn("too far away", err)

    def test_time_without_offset_is_utc(self):
        self.mark("pa", "2026-10-21T13:00:00")
        self.assertIn("until 2026-10-21T13:00:00Z", self.run_tool("show")[1])

    def test_bad_target_is_usage_error(self):
        for target in ("pa/", "has space", "a/b/c d"):
            with self.subTest(target=target):
                code, _, err = self.run_tool(
                    "exhausted", target, "--until", "cleared", "--reason", "r"
                )
                self.assertEqual(code, 2)
                self.assertIn(repr(target), err)

    # show

    def test_show_lists_every_role_with_availability(self):
        self.mark("pa/big#high", "cleared", "r")
        code, out, _ = self.run_tool("show")
        self.assertEqual(code, 0)
        for role in model_chain.ROLES:
            self.assertIn(role + ":\n", out)
        self.assertIn("clerk:\n  (no chain)\n", out)
        self.assertIn(
            "  1. pa/big#high [paid] exhausted pa/big#high until cleared (r)",
            out,
        )
        self.assertIn("  2. pb/large#high [paid] available", out)
        self.assertIn(
            "  3. non-deciding free-host/free-model [free] available", out
        )
        self.assertIn("local-server/local#medium [local] available", out)

    # the chain file

    def assert_chain_error(self, text, *expected):
        path = self.write_chains(text)
        code, out, err = self.run_tool("show", chains=path)
        self.assertEqual((code, out), (2, ""))
        for want in expected:
            self.assertIn(want.replace("PATH", path), err)

    def test_toml_syntax_error_names_line(self):
        self.assert_chain_error(
            '[dcfs-implementer]\nmodels = [\n  "a/b#c",\n  oops,\n]\n',
            "PATH:",
            "line 4",
        )

    def test_bad_model_spec_names_line(self):
        self.assert_chain_error(
            '[dcfs-implementer]\nmodels = [\n  "a/b#c",\n  "nomodel",\n]\n',
            "PATH:4:",
            "'nomodel'",
        )

    def test_error_is_found_in_its_own_table(self):
        self.assert_chain_error(
            '[survey]\nmodels = ["a/b#c"]\n[clerk]\nmodels = 5\n',
            "PATH:4:",
            "[clerk] models must be a list",
        )

    def test_error_in_dotted_key_names_line(self):
        self.assert_chain_error(
            '[survey]\nmodels = ["a/b#c"]\n\n'
            "dcfs-implementer.models = 5\n",
            "PATH:4:",
        )

    def test_non_string_model_names_key_line(self):
        self.assert_chain_error(
            "[survey]\nmodels = [\n  1,\n]\n", "PATH:2:", "1 is not"
        )

    def test_unknown_role_in_file_names_line(self):
        self.assert_chain_error(
            '[providers]\nx = "free"\n\n[dcfs-bogus]\n',
            "PATH:4:",
            "unknown role 'dcfs-bogus'",
        )

    def test_unknown_provider_kind_names_line(self):
        self.assert_chain_error(
            '[providers]\nx = "free"\ny = "cheap"\n',
            "PATH:3:",
            "provider 'y' has kind 'cheap'",
        )

    def test_unknown_key_in_role_names_line(self):
        self.assert_chain_error(
            '[survey]\nmodels = ["a/b#c"]\nmodel = 1\n',
            "PATH:3:",
            "unknown key 'model'",
        )

    def test_role_without_models_names_line(self):
        self.assert_chain_error(
            "[survey]\nmodels = []\n", "PATH:2:", "[survey] lists no models"
        )

    def test_error_in_a_provider_subtable_names_its_header_line(self):
        self.assert_chain_error(
            '[survey]\nmodels = ["a/b#c"]\n\n[providers.free-host]\n',
            "PATH:4:",
            "provider 'free-host' has kind",
        )

    def test_providers_not_a_table(self):
        self.assert_chain_error(
            'providers = "x"\n', "PATH:1:", "[providers] must be a table"
        )

    def test_role_not_a_table(self):
        self.assert_chain_error(
            "dcfs-mechanical = 1\n",
            "PATH:1:",
            "[dcfs-mechanical] must be a table, not int",
        )

    def test_missing_chain_file_names_path(self):
        path = os.path.join(self.dir, "absent.toml")
        code, _, err = self.run_tool("show", chains=path)
        self.assertEqual(code, 2)
        self.assertIn(path, err)

    def test_chain_file_not_utf8_names_path(self):
        path = os.path.join(self.dir, "binary.toml")
        with open(path, "wb") as f:
            f.write(b"\xff\xfe")
        code, _, err = self.run_tool("show", chains=path)
        self.assertEqual(code, 2)
        self.assertIn(path, err)

    def test_example_file_has_a_chain_for_every_role(self):
        code, out, _ = self.run_tool("show", chains=EXAMPLE)
        self.assertEqual(code, 0)
        self.assertNotIn("(no chain)", out)

    def test_default_paths_and_environment(self):
        self.assertEqual(
            model_chain.chains_path(None, {"HOME": "/h"}),
            "/h/.config/dcfs/model_chains.toml",
        )
        self.assertEqual(
            model_chain.chains_path(None, {"DCFS_MODEL_CHAINS": "/e.toml"}),
            "/e.toml",
        )
        self.assertEqual(model_chain.chains_path("/f", {"HOME": "/h"}), "/f")
        self.assertEqual(
            model_chain.state_path(None, {"HOME": "/h"}),
            "/h/.cache/dcfs/model_availability.json",
        )
        self.assertEqual(
            model_chain.state_path(
                None, {"DCFS_MODEL_AVAILABILITY": "/s.json"}
            ),
            "/s.json",
        )
        self.assertEqual(model_chain.state_path("/g", {"HOME": "/h"}), "/g")

    # the state file

    def assert_state_error(self, text, *expected):
        self.write_state(text)
        code, _, err = self.pick("survey")
        self.assertEqual(code, 2)
        self.assertIn(self.state, err)
        for want in expected:
            self.assertIn(want, err)

    def test_state_file_not_json(self):
        self.assert_state_error("{not json", "cannot read")

    def test_state_file_without_marks(self):
        self.assert_state_error("[]", '"marks"')
        self.assert_state_error('{"other": 1}', '"marks"')

    def test_state_mark_not_an_object(self):
        self.assert_state_error('{"marks": {"pa": 1}}', "'pa'", "not an object")

    def test_state_mark_without_reason(self):
        self.assert_state_error(
            '{"marks": {"pa": {"until": null}}}', "'pa'", "no string reason"
        )

    def test_state_mark_without_until(self):
        self.assert_state_error(
            '{"marks": {"pa": {"reason": "r"}}}', "'pa'", "has no until"
        )

    def test_state_mark_with_bad_until(self):
        for until in ("5", '["x"]', '"soon"'):
            with self.subTest(until=until):
                self.assert_state_error(
                    '{"marks": {"pa": {"until": %s, "reason": "r"}}}' % until,
                    "'pa'",
                    "not a time or null",
                )

    def test_state_round_trips_through_the_file(self):
        self.mark("pa", "2026-10-22T00:00:00Z", "cap")
        with open(self.state, encoding="utf-8") as f:
            data = json.load(f)
        self.assertEqual(
            data,
            {
                "marks": {
                    "pa": {"until": "2026-10-22T00:00:00Z", "reason": "cap"}
                }
            },
        )

    def test_unwritable_state_is_reported_and_leaves_no_temp_file(self):
        with mock.patch("os.replace", side_effect=OSError("disk full")):
            code, _, err = self.run_tool(
                "exhausted", "pa", "--until", "cleared", "--reason", "r"
            )
        self.assertEqual(code, 2)
        self.assertIn(f"cannot write state file {self.state}: disk full", err)
        self.assertEqual(os.listdir(self.dir), ["chains.toml"])

    # from-error

    def test_from_error_free_cap_marks_the_provider(self):
        code, out, _ = self.run_tool(
            "from-error",
            "--model",
            "free-host/free-model",
            "Free usage limit reached",
        )
        self.assertEqual(code, 0)
        self.assertEqual(
            out,
            "exhausted free-host until 2026-10-22T00:00:00Z: free usage cap\n",
        )
        self.assertEqual(self.pick("dcfs-reviewer")[1], "pa/big#high\n")

    WORKERS_AI_REFUSAL = (
        "AiError: AiError: you have used up your daily free allocation of "
        "10,000 neurons, please upgrade to Cloudflare's Workers Paid plan "
        "if you would like to continue usage.")

    def workers_ai_refusal(self, used, resets="2026-10-21T18:30:00Z"):
        """from-error on Workers AI's refusal, the meter reading `used`
        neurons of the day, reset at `resets` (None: the meter cannot be
        read). The reset is not the next midnight, so a mark to it is told
        apart from the fallback."""
        def read():
            if used is None:
                raise cloudflare_meter.CloudflareMeterError("HTTP 503")
            return cloudflare_meter.Status(
                used, cloudflare_meter.ALLOWANCE, resets)
        self.cloudflare_meter = read
        return self.run_tool("from-error", "--model", "free-host/free-model",
                             self.WORKERS_AI_REFUSAL)

    def test_from_error_workers_ai_marks_to_the_meters_reset_when_spent(self):
        # Workers AI's answer once the day's free neurons are spent
        # (c3-cf-glm-4.7-flash s05, 2026-11-10).
        code, out, _ = self.workers_ai_refusal(10000)
        self.assertEqual(code, 0)
        self.assertEqual(
            out,
            "exhausted free-host until 2026-10-21T18:30:00Z: Workers AI "
            "daily free neurons used up\n",
        )

    def test_from_error_workers_ai_refusal_the_meter_contradicts_lapses(self):
        # On 2026-11-11 Workers AI refused at 00:02Z and 03:09Z while the
        # meter read 0 neurons of the day (Main msg 667): the provider is
        # not marked, and the meter foreman reads before the next job
        # decides.
        code, out, _ = self.workers_ai_refusal(0)
        self.assertEqual(code, model_chain.EXIT_NOTHING_MARKED)
        self.assertEqual(
            out,
            "not marked: the meter shows room, so the refusal is stale: "
            "Workers AI daily free neurons used up\n",
        )
        self.assertIn("non-deciding free-host/free-model",
                      self.pick("dcfs-reviewer")[1])

    def test_a_stale_workers_ai_refusal_keeps_a_live_mark(self):
        # A mark already standing (a credit refusal, until cleared) is not
        # replaced by a stale refusal's.
        self.mark("free-host", "cleared", "credit")
        self.workers_ai_refusal(0)
        with open(self.state, encoding="utf-8") as f:
            marks = json.load(f)["marks"]
        self.assertEqual(marks["free-host"],
                         {"until": None, "reason": "credit"})

    def test_from_error_workers_ai_with_no_meter_marks_to_midnight(self):
        code, out, _ = self.workers_ai_refusal(None)
        self.assertEqual(code, 0)
        self.assertIn("exhausted free-host until 2026-10-22T00:00:00Z", out)

    def test_from_error_rate_limit_marks_only_the_model(self):
        code, out, _ = self.run_tool(
            "from-error", "--model", "pa/mid#medium", "HTTP 429"
        )
        self.assertEqual(code, 0)
        self.assertIn("exhausted pa/mid#medium until 2026-10-21T13:00:00Z", out)
        self.assertEqual(self.pick("dcfs-implementer")[1], "pb/large#medium\n")
        self.assertEqual(self.pick("dcfs-protocol")[1], "pa/big#high\n")

    def test_from_error_classification(self):
        midnight = "2026-10-22T00:00:00Z"
        hour = "2026-10-21T13:00:00Z"
        # The Go refusal with no meter to read falls back to five hours.
        five_hours = "2026-10-21T17:00:00Z"
        half_hour = "2026-10-21T12:30:00Z"
        cases = [
            ("Free usage limit reached", "provider", midnight),
            ("Error: Invalid API Key", "provider", hour),
            ("invalid api key", "provider", hour),
            (
                "opencode error provider.transport: Timed out waiting for "
                "response headers",
                "model",
                half_hour,
            ),
            (
                "opencode error provider.transport: Timed out waiting for "
                "response headers after 1215 s",
                "model",
                half_hour,
            ),
            ("HTTP 429 Too Many Requests", "model", hour),
            ("HTTP/1.1 429", "model", hour),
            ("status: 429", "model", hour),
            ("Request failed with status code 429", "model", hour),
            ("429 Too Many Requests", "model", hour),
            ("429 RESOURCE_EXHAUSTED: quota", "model", hour),
            ("rate limit exceeded", "model", hour),
            ("You are being rate-limited", "model", hour),
            ("Credit balance is too low", "provider", None),
            (
                "Your credit balance is too low to access the Anthropic API",
                "provider",
                None,
            ),
            (
                "opencode error provider.quota: Go usage limit exceeded",
                "provider",
                five_hours,
            ),
        ]
        for text, scope, until in cases:
            with self.subTest(text=text):
                found = model_chain.classify_error(text, NOW)
                self.assertIsNotNone(found)
                self.assertEqual(found.scope, scope)
                got = None
                if found.until is not None:
                    got = model_chain.format_time(found.until)
                self.assertEqual(got, until)

    def test_from_error_429_uses_the_reset_time(self):
        code, out, _ = self.run_tool(
            "from-error",
            "--model",
            "pa/mid#medium",
            "--retry-after-ms",
            "90000",
            "HTTP 429",
        )
        self.assertEqual(code, 0)
        self.assertEqual(
            out,
            "exhausted pa/mid#medium until 2026-10-21T12:01:30Z: "
            "rate limited (HTTP 429)\n",
        )
        self.assertEqual(self.pick("dcfs-implementer")[1], "pb/large#medium\n")

    def test_from_error_429_reset_time_is_capped(self):
        # OpenCode caps its own retry delay at 15 minutes.
        for ms in ("900000", "900001", "86400000", str(10**30)):
            with self.subTest(ms=ms):
                found = model_chain.classify_error("HTTP 429", NOW, int(ms))
                self.assertEqual(
                    model_chain.format_time(found.until), "2026-10-21T12:15:00Z"
                )

    def test_from_error_agy_quota_marks_until_its_own_reset(self):
        # agy's spent-quota line names when the window refreshes
        # (docs/plan/notes/agy-quota-2026-11-01.md: "Resets in 4h45m45s",
        # the reset_time of the Claude and GPT five-hour bucket of
        # `agy -p /usage`); the fixed hour or OpenCode's 15 minutes would
        # send the next job into the same wall.
        line = ("error: Individual quota reached. Please upgrade your "
                "subscription to increase your limits. Resets in {}. "
                "(response may be truncated)")
        for wait, seconds in (("4h45m45s", 4 * 3600 + 45 * 60 + 45),
                              ("33m", 33 * 60), ("2h", 2 * 3600),
                              ("50s", 50)):
            with self.subTest(wait=wait):
                found = model_chain.classify_error(line.format(wait), NOW)
                self.assertEqual(found.scope, "model")
                self.assertEqual(
                    found.until,
                    NOW + datetime.timedelta(seconds=seconds))

    def test_from_error_agy_quota_wait_is_capped_at_a_week(self):
        # The cap is taken before any time arithmetic, so a wait too large
        # for a timedelta or for int() still marks (a week) and does not
        # crash from-error.
        line = "error: Individual quota reached. Resets in {}."
        for wait in ("200h", "169h", "99999999999999999999h",
                     "9" * 5000 + "h"):
            with self.subTest(wait=wait[:12]):
                found = model_chain.classify_error(line.format(wait), NOW)
                self.assertEqual(
                    found.until, NOW + datetime.timedelta(days=7))

    def test_from_error_agy_quota_zero_padded_wait_is_its_value(self):
        found = model_chain.classify_error(
            "error: Individual quota reached. Resets in 0000000002h.", NOW)
        self.assertEqual(found.until, NOW + datetime.timedelta(hours=2))

    def test_from_error_agy_quota_without_a_reset_keeps_the_hour(self):
        found = model_chain.classify_error(
            "error: Individual quota reached.", NOW)
        self.assertEqual(
            model_chain.format_time(found.until), "2026-10-21T13:00:00Z")

    def test_from_error_429_insane_reset_time_keeps_the_hour(self):
        for ms in (0, -1, -900000):
            with self.subTest(ms=ms):
                code, out, _ = self.run_tool(
                    "from-error",
                    "--model",
                    "pa/mid#medium",
                    f"--retry-after-ms={ms}",
                    "HTTP 429",
                )
                self.assertEqual(code, 0)
                self.assertIn("until 2026-10-21T13:00:00Z", out)

    def test_from_error_spend_cap_429_keeps_the_hour(self):
        # Anthropic's spend-cap 429 carries no Retry-After, so OpenCode
        # passes no retryAfterMs.
        found = model_chain.classify_error(
            "HTTP 429: enforced_spend_limit_reached", NOW
        )
        self.assertEqual(
            model_chain.format_time(found.until), "2026-10-21T13:00:00Z"
        )

    def test_the_reset_time_changes_only_the_429_row(self):
        for text, until in (
            ("Free usage limit reached", "2026-10-22T00:00:00Z"),
            ("Invalid API Key", "2026-10-21T13:00:00Z"),
            # The Go row reads the meter, not the error's own wait; with no
            # meter it falls back to five hours either way.
            ("Go usage limit exceeded", "2026-10-21T17:00:00Z"),
        ):
            with self.subTest(text=text):
                found = model_chain.classify_error(text, NOW, 60000)
                self.assertEqual(model_chain.format_time(found.until), until)
        found = model_chain.classify_error("Credit balance is too low", NOW, 1)
        self.assertIsNone(found.until)

    def test_a_bare_number_is_not_a_rate_limit(self):
        for text in (
            "syntax error at line 3",
            "error at line 429 of foo.py",
            "took 429 ms",
            "ratelimiter.py failed",
            "insufficient credit",
            "Timed out waiting for the build",
        ):
            with self.subTest(text=text):
                self.assertIsNone(model_chain.classify_error(text, NOW))

    def test_from_error_not_an_availability_error(self):
        code, out, _ = self.run_tool("from-error", "syntax error at line 3")
        self.assertEqual(code, model_chain.EXIT_NOTHING_MARKED)
        self.assertEqual(out, "not an availability error\n")

    def test_from_error_without_model_only_classifies(self):
        code, out, _ = self.run_tool("from-error", "Invalid API Key")
        self.assertEqual(code, 0)
        self.assertIn(
            "would exhaust (provider) until 2026-10-21T13:00:00Z", out
        )
        self.assertIn("(pass --model to mark)", out)
        self.assertFalse(os.path.exists(self.state))

    def test_from_error_local_provider_is_not_marked(self):
        code, out, _ = self.run_tool(
            "from-error", "--model", "local-server/local#medium", "HTTP 429"
        )
        self.assertEqual(code, model_chain.EXIT_NOTHING_MARKED)
        self.assertEqual(out, "local-server is local and queues: not marked\n")
        self.assertFalse(os.path.exists(self.state))

    def test_from_error_transport_timeout(self):
        # NVIDIA models hit transient transport timeouts on 2026-11-01
        # (foreman-9, foreman-10; followups F354). The timeout marks the
        # model for 30 minutes.
        text = (
            "opencode error provider.transport: Timed out waiting for "
            "response headers"
        )
        found = model_chain.classify_error(text, NOW)
        self.assertIsNotNone(found)
        self.assertEqual(found.scope, "model")
        self.assertEqual(
            found.until, NOW + datetime.timedelta(minutes=30)
        )

        longer = (
            "opencode error provider.transport: Timed out waiting for "
            "response headers after 1215 s"
        )
        found_longer = model_chain.classify_error(longer, NOW)
        self.assertIsNotNone(found_longer)
        self.assertEqual(found_longer.scope, "model")
        self.assertEqual(
            found_longer.until, NOW + datetime.timedelta(minutes=30)
        )

        self.assertIsNone(
            model_chain.classify_error("Timed out waiting for the build", NOW)
        )

    def test_from_error_transport_timeout_marks_the_model(self):
        # NVIDIA models hit transient transport timeouts on 2026-11-01
        # (foreman-9, foreman-10; followups F354). `from-error --model` marks
        # the model 30 minutes ahead.
        text = (
            "opencode error provider.transport: Timed out waiting for "
            "response headers"
        )
        code, out, _ = self.run_tool(
            "from-error", "--model", "pa/mid#medium", text
        )
        self.assertEqual(code, 0)
        self.assertIn(
            "exhausted pa/mid#medium until 2026-10-21T12:30:00Z", out
        )

    # foreman routes

    def route_chains(self):
        return self.write_chains(ROUTE_CHAINS)

    def test_reserved_routes_parse_and_pick(self):
        code, out, err = self.run_tool(
            "pick", "dcfs-implementer", chains=self.route_chains()
        )
        self.assertEqual(
            (code, out, err), (0, "agy/gemini-3.8-flash-high\n", "")
        )
        self.mark("agy")
        code, out, _ = self.run_tool(
            "pick", "dcfs-implementer", chains=self.route_chains()
        )
        self.assertEqual((code, out), (0, "max/claude-haiku-5-5#low\n"))

    def test_every_claude_effort_is_accepted_on_max(self):
        for effort in ("low", "medium", "high", "xhigh", "max"):
            with self.subTest(effort=effort):
                code, out, err = self.run_tool(
                    "foreman-args", f"max/claude-haiku-5-5#{effort}"
                )
                self.assertEqual((code, err), (0, ""))
                self.assertIn(f"--effort {effort}\n", out)

    def test_agy_entry_with_a_variant_is_refused_with_the_line(self):
        self.assert_chain_error(
            '[survey]\nmodels = [\n  "pa/x#low",\n'
            '  "agy/gemini-3.8-flash#high",\n]\n',
            "PATH:4:",
            "'agy/gemini-3.8-flash#high'",
            "agy takes no #variant",
        )

    def test_max_entry_with_an_unknown_effort_is_refused_with_the_line(self):
        self.assert_chain_error(
            '[survey]\nmodels = [\n  "pa/x#low",\n'
            '  "max/claude-haiku-5-5#bogus",\n]\n',
            "PATH:4:",
            "'max/claude-haiku-5-5#bogus'",
            "effort 'bogus'",
            "low, medium, high, xhigh, max",
        )

    def test_api_entry_with_an_unknown_effort_is_refused_with_the_line(self):
        # F1152: api/MODEL#EFFORT is the claude CLI on the API, so its
        # effort is checked as max/'s is.
        self.assert_chain_error(
            '[survey]\nmodels = [\n  "pa/x#low",\n'
            '  "api/claude-opus-5-5#bogus",\n]\n',
            "PATH:4:",
            "'api/claude-opus-5-5#bogus'",
            "effort 'bogus'",
            "low, medium, high, xhigh, max",
        )

    def test_a_non_deciding_route_entry_is_checked_too(self):
        self.assert_chain_error(
            '[survey]\nmodels = ["pa/x#low"]\n'
            'non_deciding = ["agy/gemini-3.8-flash#high"]\n',
            "PATH:3:",
            "agy takes no #variant",
        )

    def test_a_reserved_name_in_another_case_is_not_an_opencode_provider(self):
        for entry in ("Max/claude-haiku-5-5#low", "AGY/gemini-3.8-flash-high"):
            with self.subTest(entry=entry):
                self.assert_chain_error(
                    f'[survey]\nmodels = ["{entry}"]\n',
                    "PATH:2:",
                    repr(entry),
                    "reserved",
                )

    def test_providers_naming_a_route_must_say_subscription(self):
        for name in ("max", "agy"):
            for kind in ("free", "local", "paid"):
                with self.subTest(provider=name, kind=kind):
                    self.assert_chain_error(
                        f'[providers]\nx = "free"\n{name} = "{kind}"\n',
                        "PATH:3:",
                        f"provider '{name}' has kind '{kind}'",
                        "subscription",
                    )
        path = self.write_chains(
            '[providers]\nmax = "subscription"\nagy = "subscription"\n'
            '[survey]\nmodels = ["agy/gemini-3.8-flash"]\n'
        )
        self.assertEqual(self.run_tool("show", chains=path)[0], 0)

    def test_a_reserved_name_in_another_case_is_not_a_provider(self):
        self.assert_chain_error(
            '[providers]\nMax = "paid"\n', "PATH:2:", "reserved"
        )

    def test_subscription_is_a_kind_for_any_provider(self):
        path = self.write_chains(
            '[providers]\nopencode-go = "subscription"\n'
            '[survey]\nmodels = ["opencode-go/glm#high"]\n'
        )
        code, out, _ = self.run_tool("show", chains=path)
        self.assertEqual(code, 0)
        self.assertIn("opencode-go/glm#high [subscription] available", out)

    def test_show_calls_the_routes_subscription_without_a_providers_entry(self):
        code, out, _ = self.run_tool("show", chains=self.route_chains())
        self.assertEqual(code, 0)
        self.assertIn("agy/gemini-3.8-flash-high [subscription]", out)
        self.assertIn("max/claude-haiku-5-5#low [subscription]", out)
        self.assertIn("pc/claude-haiku-5-5#low [paid]", out)

    def test_foreman_args_for_max(self):
        code, out, err = self.run_tool(
            "foreman-args", "max/claude-haiku-5-5#low"
        )
        self.assertEqual(
            (code, out, err),
            (0, "--backend claude\n--model claude-haiku-5-5\n"
                "--effort low\n", ""),
        )

    def test_foreman_args_for_max_without_an_effort(self):
        code, out, _ = self.run_tool("foreman-args", "max/sonnet")
        self.assertEqual(
            (code, out), (0, "--backend claude\n--model sonnet\n")
        )

    def test_foreman_args_for_api_carries_the_effort(self):
        # F1152: api/MODEL#EFFORT runs as max/MODEL#EFFORT does, with the
        # effort as foreman's --effort; the model keeps its api/ prefix,
        # which is what puts foreman on the API route (api_route.py).
        code, out, err = self.run_tool(
            "foreman-args", "api/claude-opus-5-5#medium"
        )
        self.assertEqual(
            (code, out, err),
            (0, "--backend api\n--model api/claude-opus-5-5\n"
                "--effort medium\n", ""),
        )
        code, out, _ = self.run_tool("foreman-args", "api/claude-opus-5-5")
        self.assertEqual(
            (code, out),
            (0, "--backend api\n--model api/claude-opus-5-5\n"),
        )

    def test_foreman_args_role_adds_the_role_flag(self):
        # F1029: `foreman.py ... $(model_chain.py foreman-args ENTRY --role
        # ROLE)` names the role, so foreman routes through its chain.
        code, out, err = self.run_tool(
            "foreman-args", "max/claude-haiku-5-5#low",
            "--role", "dcfs-mechanical"
        )
        self.assertEqual(
            (code, out, err),
            (0, "--backend claude\n--model claude-haiku-5-5\n"
                "--effort low\n--role dcfs-mechanical\n", ""),
        )

    def test_foreman_args_role_must_be_a_known_role(self):
        code, out, err = self.run_tool(
            "foreman-args", "max/sonnet", "--role", "no-such-role"
        )
        self.assertEqual((code, out), (2, ""))
        self.assertIn("no-such-role", err)
        self.assertIn("dcfs-implementer", err)

    def test_foreman_args_role_must_not_be_empty(self):
        # "" is a role the caller named: the README's exit-2 line covers an
        # empty --role as it does an unknown one, and the flags must not
        # launch foreman as if no role had been said.
        code, out, err = self.run_tool(
            "foreman-args", "max/sonnet", "--role", ""
        )
        self.assertEqual((code, out), (2, ""))
        self.assertIn("unknown role ''", err)
        self.assertIn("dcfs-implementer", err)

    def test_foreman_args_for_agy(self):
        code, out, err = self.run_tool(
            "foreman-args", "agy/gemini-3.8-flash-high"
        )
        self.assertEqual(
            (code, out, err),
            (0, "--backend agy\n--model gemini-3.8-flash-high\n", ""),
        )

    def test_foreman_args_for_an_opencode_model_keeps_the_variant(self):
        # foreman's opencode backend passes --model whole to `opencode run`
        # and says "put a variant in the model name" (tools/agents/README.md,
        # foreman "OpenCode backend").
        code, out, err = self.run_tool(
            "foreman-args", "opencode-go/kimi-k2.7-code#high"
        )
        self.assertEqual(
            (code, out, err),
            (0, "--backend opencode\n"
                "--model opencode-go/kimi-k2.7-code#high\n", ""),
        )
        code, out, _ = self.run_tool("foreman-args", "pa/mid")
        self.assertEqual(
            (code, out), (0, "--backend opencode\n--model pa/mid\n")
        )

    def test_foreman_args_needs_no_chain_file_or_state(self):
        code, out, _ = self.run_tool(
            "foreman-args",
            "agy/gemini-3.8-flash-high",
            chains=os.path.join(self.dir, "absent.toml"),
        )
        self.assertEqual(code, 0)
        self.assertFalse(os.path.exists(self.state))
        self.assertIn("--backend agy", out)

    # foreman-args --review ROLE: foreman refuses an agy review of a claude
    # or opencode worker without --review-model, so a chain-driven dispatch
    # names the review the chain's reviewer role picks.

    def test_foreman_args_review_names_the_reviewer_the_role_picks(self):
        code, out, err = self.run_tool(
            "foreman-args", "max/sonnet", "--review", "dcfs-reviewer"
        )
        self.assertEqual(
            (code, out, err),
            (0, "--backend claude\n--model sonnet\n"
                "--review-backend opencode\n"
                "--review-model pa/big#high\n", ""),
        )

    def test_foreman_args_review_skips_an_exhausted_reviewer(self):
        self.mark("pa")
        code, out, _ = self.run_tool(
            "foreman-args", "agy/gemini-3.8-flash-high",
            "--review", "dcfs-reviewer",
        )
        self.assertEqual(code, 0)
        self.assertIn("--review-model pb/large#high\n", out)

    def test_foreman_args_review_maps_a_max_and_an_agy_reviewer(self):
        for entry, flags in (
            ("max/claude-haiku-5-5#low",
             "--review-backend claude\n--review-model claude-haiku-5-5\n"),
            ("agy/gemini-3.8-flash-high",
             "--review-backend agy\n"
             "--review-model gemini-3.8-flash-high\n"),
        ):
            with self.subTest(entry=entry):
                chains = self.write_chains(
                    '[dcfs-reviewer]\nmodels = ["%s"]\n' % entry)
                code, out, _ = self.run_tool(
                    "foreman-args", "pa/mid", "--review", "dcfs-reviewer",
                    chains=chains,
                )
                self.assertEqual(code, 0)
                self.assertTrue(out.endswith(flags), out)

    def test_foreman_args_review_picks_an_api_reviewer(self):
        # foreman runs a review on the API route (--review-backend api), so
        # an api/ entry is a reviewer like any other, its effort kept in the
        # review model, which the route reads.
        chains = self.write_chains(
            '[dcfs-reviewer]\n'
            'models = ["api/claude-opus-5-5#medium", "pa/big#high"]\n')
        code, out, err = self.run_tool(
            "foreman-args", "pa/mid", "--review", "dcfs-reviewer",
            chains=chains,
        )
        self.assertEqual(
            (code, out),
            (0, "--backend opencode\n--model pa/mid\n"
                "--review-backend api\n"
                "--review-model api/claude-opus-5-5#medium\n"))
        self.assertNotIn("api/claude-opus-5-5", err)

    def test_foreman_args_review_of_api_entries_only_picks_the_first(self):
        chains = self.write_chains(
            '[dcfs-reviewer]\nmodels = ["api/claude-opus-5-5#medium", '
            '"api/claude-haiku-5-5"]\n')
        code, out, err = self.run_tool(
            "foreman-args", "pa/mid", "--review", "dcfs-reviewer",
            chains=chains,
        )
        self.assertEqual(
            (code, out),
            (0, "--backend opencode\n--model pa/mid\n"
                "--review-backend api\n"
                "--review-model api/claude-opus-5-5#medium\n"))
        self.assertNotIn("api/", err)

    def test_foreman_args_review_with_the_chain_exhausted_prints_nothing(self):
        self.mark("pa")
        self.mark("pb")
        code, out, err = self.run_tool(
            "foreman-args", "max/sonnet", "--review", "dcfs-reviewer"
        )
        self.assertEqual((code, out), (3, ""))
        self.assertIn("every model in its chain is exhausted", err)

    def test_foreman_args_review_refuses_an_unknown_role(self):
        code, out, err = self.run_tool(
            "foreman-args", "max/sonnet", "--review", "nobody"
        )
        self.assertEqual((code, out), (2, ""))
        self.assertIn("unknown role 'nobody'", err)

    def test_foreman_args_review_refuses_an_empty_role(self):
        # An unset shell variable in $(...) must not drop the review.
        code, out, err = self.run_tool(
            "foreman-args", "max/sonnet", "--review", ""
        )
        self.assertEqual((code, out), (2, ""))
        self.assertIn("unknown role ''", err)

    def test_foreman_args_review_refuses_a_bad_worker_entry_first(self):
        code, out, err = self.run_tool(
            "foreman-args", "nomodel", "--review", "dcfs-reviewer"
        )
        self.assertEqual((code, out), (2, ""))
        self.assertIn("'nomodel'", err)

    def test_foreman_args_refuses_a_bad_entry_and_says_why(self):
        for entry, why in (
            ("agy/gemini-3.8-flash#high", "agy takes no #variant"),
            ("max/claude-haiku-5-5#bogus", "effort 'bogus'"),
            ("nomodel", "is not provider/model#variant"),
            ("Max/claude-haiku-5-5#low", "reserved"),
            ("max/", "is not provider/model#variant"),
        ):
            with self.subTest(entry=entry):
                code, out, err = self.run_tool("foreman-args", entry)
                self.assertEqual((code, out), (2, ""))
                self.assertIn(repr(entry), err)
                self.assertIn(why, err)

    def test_a_mark_on_max_covers_max_and_no_other_route(self):
        self.mark("max", "+2d", "weekly quota 4% left")
        chains = self.route_chains()
        self.assertEqual(
            self.run_tool("pick", "dcfs-implementer", chains=chains)[1],
            "agy/gemini-3.8-flash-high\n",
        )
        self.mark("agy")
        code, out, err = self.run_tool(
            "pick", "dcfs-implementer", chains=chains
        )
        self.assertEqual((code, out), (0, "pc/claude-haiku-5-5#low\n"))
        self.assertIn(
            "max/claude-haiku-5-5#low (max until 2026-10-23T12:00:00Z "
            "(weekly quota 4% left))",
            err,
        )

    def test_a_mark_on_an_opencode_provider_leaves_the_routes_alone(self):
        self.mark("anthropic")
        code, out, _ = self.run_tool(
            "pick", "dcfs-implementer", chains=self.route_chains()
        )
        self.assertEqual((code, out), (0, "agy/gemini-3.8-flash-high\n"))
        self.mark("agy")
        code, out, _ = self.run_tool(
            "pick", "dcfs-implementer", chains=self.route_chains()
        )
        self.assertEqual((code, out), (0, "max/claude-haiku-5-5#low\n"))

    def test_exhausted_takes_a_route_as_a_target(self):
        code, out, _ = self.run_tool(
            "exhausted", "agy", "--until", "+1d", "--reason", "weekly"
        )
        self.assertEqual(code, 0)
        self.assertIn("marked agy until 2026-10-22T12:00:00Z (weekly)", out)

    def test_example_file_names_both_routes_and_every_entry_has_args(self):
        code, out, _ = self.run_tool("show", chains=EXAMPLE)
        self.assertEqual(code, 0)
        self.assertRegex(out, r"\d+\. agy/\S+ \[subscription\]")
        self.assertRegex(out, r"\d+\. max/\S+#\w+ \[subscription\]")
        chains = model_chain.load_chains(EXAMPLE)
        entries = {
            entry
            for role in chains.roles.values()
            for entry in role.models + role.non_deciding
        }
        for entry in sorted(entries):
            with self.subTest(entry=entry):
                code, out, _ = self.run_tool("foreman-args", entry)
                self.assertEqual(code, 0)
                self.assertTrue(out.startswith("--backend "))

    # The OpenCode Go meter

    def go_chains(self):
        return self.write_chains(GO_CHAINS)

    def go_status(self, week=0.5, five=0.1, month=0.1):
        """A Go status as the reader returns it; each figure a fraction of
        its window's limit (1.0 is used up)."""
        status = json.loads(read_testdata("opencode_go_status.json"))
        for name, fraction in (("fiveHour", five), ("week", week),
                               ("month", month)):
            meter = status["access"]["meters"][name]
            meter["usedMicroCents"] = str(
                int(int(meter["limitMicroCents"]) * fraction))
        return opencode_go.parse_status(json.dumps(status))

    def serve(self, status):
        self.go_meter_calls = 0

        def read():
            self.go_meter_calls += 1
            return status

        self.go_meter = read

    def pick_go(self):
        return self.run_tool(
            "pick", "dcfs-implementer", chains=self.go_chains()
        )

    def test_pick_skips_go_whose_week_is_used_up_and_names_the_reset(self):
        self.serve(self.go_status(week=1.0))
        code, out, err = self.pick_go()
        self.assertEqual((code, out), (0, "pb/large#medium\n"))
        self.assertEqual(
            err,
            "pick: skipped opencode-go/glm#high (opencode-go week window "
            "used up, resets 2026-10-26T00:00:00Z); opencode-go/kimi#high "
            "(opencode-go week window used up, resets 2026-10-26T00:00:00Z)"
            "\n",
        )

    def test_pick_takes_go_while_every_window_has_room(self):
        self.serve(self.go_status(week=0.99, five=0.99, month=0.99))
        code, out, err = self.pick_go()
        self.assertEqual((code, out, err), (0, "opencode-go/glm#high\n", ""))

    def test_pick_names_each_window_that_is_used_up(self):
        self.serve(self.go_status(five=1.0, month=1.0))
        code, out, err = self.pick_go()
        self.assertEqual((code, out), (0, "pb/large#medium\n"))
        self.assertIn(
            "opencode-go five-hour window used up, resets "
            "2026-10-24T12:26:58Z; opencode-go month window used up, "
            "resets 2026-11-24T07:20:38Z",
            err,
        )

    def test_pick_skips_a_used_up_go_window_whatever_the_account_balance(self):
        # Nothing public says the balance pays past a used-up window, so a
        # status that says useBalance does not take the entry past the gate.
        status = json.loads(read_testdata("opencode_go_status.json"))
        status["useBalance"] = True
        meter = status["access"]["meters"]["week"]
        meter["usedMicroCents"] = meter["limitMicroCents"]
        self.serve(opencode_go.parse_status(json.dumps(status)))
        code, out, err = self.pick_go()
        self.assertEqual((code, out), (0, "pb/large#medium\n"))
        self.assertIn("opencode-go week window used up", err)

    def test_a_non_deciding_go_extra_is_gated_like_a_chain_entry(self):
        chains = self.write_chains(
            '[dcfs-implementer]\nmodels = ["pb/large#medium"]\n'
            'non_deciding = ["opencode-go/glm#high", "free-host/free-model"]\n')
        self.serve(self.go_status(week=1.0))
        code, out, err = self.run_tool(
            "pick", "dcfs-implementer", chains=chains)
        self.assertEqual(
            (code, out, self.go_meter_calls),
            (0, "pb/large#medium\nnon-deciding free-host/free-model\n", 1))
        self.serve(self.go_status(week=0.5))
        code, out, err = self.run_tool(
            "pick", "dcfs-implementer", chains=chains)
        self.assertIn("non-deciding opencode-go/glm#high", out)

    def test_pick_reads_the_go_meter_once_however_many_go_entries(self):
        self.serve(self.go_status(week=1.0))
        self.pick_go()
        self.assertEqual(self.go_meter_calls, 1)

    def test_pick_does_not_read_the_go_meter_for_a_chain_without_go(self):
        self.serve(self.go_status(week=1.0))
        self.assertEqual(self.pick("dcfs-implementer")[:2],
                         (0, "pa/mid#medium\n"))
        self.assertEqual(self.go_meter_calls, 0)

    def test_a_mark_still_skips_go_without_reading_the_meter(self):
        self.serve(self.go_status())
        self.mark("opencode-go", "cleared", "Go usage limit exceeded")
        code, out, err = self.pick_go()
        self.assertEqual((code, out), (0, "pb/large#medium\n"))
        self.assertIn("Go usage limit exceeded", err)
        self.assertEqual(self.go_meter_calls, 0)

    def test_the_whole_chain_used_up_names_the_go_windows(self):
        self.serve(self.go_status(week=1.0))
        self.mark("pb")
        code, out, err = self.pick_go()
        self.assertEqual((code, out), (model_chain.EXIT_EXHAUSTED, ""))
        self.assertIn("every model in its chain is exhausted", err)
        self.assertIn("opencode-go week window used up, resets "
                      "2026-10-26T00:00:00Z", err)

    def test_pick_behaves_as_before_when_the_go_meter_fails_and_says_why(self):
        def fail():
            raise opencode_go.GoMeterError("Go status: HTTP 503")

        self.go_meter = fail
        code, out, err = self.pick_go()
        self.assertEqual((code, out), (0, "opencode-go/glm#high\n"))
        self.assertEqual(
            err,
            "pick: cannot read the Go meter, not checking its windows: "
            "Go status: HTTP 503\n",
        )

    def test_a_failing_go_meter_is_read_once_and_said_once(self):
        calls = []

        def fail():
            calls.append(1)
            raise opencode_go.GoMeterError("Go status: HTTP 503")

        self.go_meter = fail
        self.mark("opencode-go/glm")
        code, out, err = self.pick_go()
        self.assertEqual((code, out), (0, "opencode-go/kimi#high\n"))
        self.assertEqual(len(calls), 1)
        self.assertEqual(err.count("cannot read the Go meter"), 1)

    def test_a_go_meter_that_fails_otherwise_fails_open_and_says_why(self):
        # A reader that raises something that is not a GoMeterError (a bug,
        # an exception from the standard library) must not take down pick,
        # nor put the exception's own text, which may quote a secret, on
        # stderr beyond its type.
        def broken():
            raise ValueError("Invalid header value b'Bearer SECRET'")

        self.go_meter = broken
        code, out, err = self.pick_go()
        self.assertEqual((code, out), (0, "opencode-go/glm#high\n"))
        self.assertEqual(
            err,
            "pick: cannot read the Go meter, not checking its windows: "
            "ValueError\n",
        )
        self.assertNotIn("SECRET", err)

    def test_the_default_reader_reads_the_opencode_database_under_home(self):
        # No database there: the reader's own error is the reason.
        code, out, err = self.run_tool(
            "pick", "dcfs-implementer", chains=self.go_chains(),
            environ={"HOME": self.dir})
        self.assertEqual((code, out), (0, "opencode-go/glm#high\n"))
        self.assertIn("cannot read the Go meter", err)
        self.assertIn("opencode.db", err)

    # from-error and the Go plan's own quota refusal: the refusal was
    # classified "not an availability error", so opencode-go was never
    # marked and pick fell back nowhere.

    def test_from_error_go_quota_marks_the_provider_until_the_reset(self):
        # The refusal names no window; the mark runs until the reset of the
        # used-up window the meter shows: the five-hour window if it is used
        # up, else the week's.
        for five, week, until in (
            (1.0, 0.5, "2026-10-24T12:26:58Z"),
            (0.1, 1.0, "2026-10-26T00:00:00Z"),
            (1.0, 1.0, "2026-10-24T12:26:58Z"),
        ):
            with self.subTest(five=five, week=week):
                self.serve(self.go_status(five=five, week=week))
                code, out, _ = self.run_tool(
                    "from-error",
                    "--model",
                    "opencode-go/kimi-k3.1-pro",
                    "opencode error provider.quota: Go usage limit exceeded",
                )
                self.assertEqual(code, 0)
                self.assertEqual(
                    out,
                    "exhausted opencode-go until %s: Go usage limit exceeded\n"
                    % until,
                )
        # The mark is what pick now skips on, so the chain falls back.
        code, out, err = self.run_tool(
            "pick", "dcfs-implementer", chains=self.go_chains())
        self.assertEqual((code, out), (0, "pb/large#medium\n"))
        self.assertIn(
            "opencode-go/glm#high (opencode-go until 2026-10-24T12:26:58Z "
            "(Go usage limit exceeded))",
            err,
        )

    def test_from_error_go_quota_without_model_only_classifies(self):
        self.serve(self.go_status(week=1.0))
        code, out, _ = self.run_tool(
            "from-error",
            "opencode error provider.quota: Go usage limit exceeded",
        )
        self.assertEqual(code, 0)
        self.assertIn("would exhaust (provider) until 2026-10-26T00:00:00Z",
                      out)
        self.assertIn("(pass --model to mark)", out)
        self.assertFalse(os.path.exists(self.state))

    def test_from_error_go_quota_with_an_unreadable_meter(self):
        def refused():
            raise opencode_go.GoMeterError("Go status: HTTP 503")

        def broken():
            # An exception whose text may quote the credential, as
            # http.client's does (pick's Go gate prints only its type), must
            # not reach the output either.
            raise ValueError("Invalid header value b'Bearer SECRET'")

        for reader in (refused, broken):
            with self.subTest(reader=reader.__name__):
                self.go_meter = reader
                code, out, _ = self.run_tool(
                    "from-error", "--model", "opencode-go/glm#high",
                    "Go usage limit exceeded",
                )
                self.assertEqual(code, 0)
                self.assertEqual(
                    out,
                    "exhausted opencode-go until 2026-10-21T17:00:00Z: "
                    "Go usage limit exceeded\n",
                )
                self.assertNotIn("SECRET", out)

    def test_from_error_reads_the_meter_only_for_the_go_quota_text(self):
        self.serve(self.go_status(week=1.0))
        code, _, _ = self.run_tool(
            "from-error", "--model", "pa/mid#medium", "HTTP 429")
        self.assertEqual(code, 0)
        self.assertEqual(self.go_meter_calls, 0)
        code, _, _ = self.run_tool(
            "from-error", "--model", "opencode-go/glm#high",
            "Go usage limit exceeded",
        )
        self.assertEqual(code, 0)
        self.assertEqual(self.go_meter_calls, 1)

    # The ChatGPT Plus meter (Sol, openai/*)

    FIVE_RESET = "2026-10-24T23:24:24Z"
    WEEK_RESET = "2026-10-31T18:24:24Z"

    def sol_chains(self):
        return self.write_chains(SOL_CHAINS)

    def serve_codex(self, five=6, week=1):
        """Serves the recorded Plus status with the windows used this many
        percent, counting reads."""
        body = json.loads(read_testdata("codex_wham_usage.json"))
        body["rate_limit"]["primary_window"]["used_percent"] = five
        body["rate_limit"]["secondary_window"]["used_percent"] = week
        status = codex_meter.parse_status(json.dumps(body))
        self.codex_meter_calls = 0

        def read():
            self.codex_meter_calls += 1
            return status

        self.codex_meter = read

    def pick_sol(self):
        return self.run_tool(
            "pick", "dcfs-implementer", chains=self.sol_chains())

    def test_pick_skips_openai_whose_five_hour_window_is_used_up(self):
        self.serve_codex(five=100)
        self.go_meter = lambda: self.go_status()
        code, out, err = self.pick_sol()
        self.assertEqual((code, out), (0, "opencode-go/glm#high\n"))
        self.assertEqual(
            err,
            "pick: skipped openai/gpt-6.1-sol (openai five-hour window used "
            "up, resets %s)\n" % self.FIVE_RESET)

    def test_pick_skips_openai_whose_week_is_used_up(self):
        self.serve_codex(week=100)
        self.go_meter = lambda: self.go_status()
        code, out, err = self.pick_sol()
        self.assertEqual((code, out), (0, "opencode-go/glm#high\n"))
        self.assertIn("openai week window used up, resets %s" % self.WEEK_RESET,
                      err)

    def test_pick_names_both_used_up_windows(self):
        self.serve_codex(five=100, week=100)
        self.go_meter = lambda: self.go_status()
        _, _, err = self.pick_sol()
        self.assertIn(
            "openai five-hour window used up, resets %s; openai week window "
            "used up, resets %s" % (self.FIVE_RESET, self.WEEK_RESET), err)

    def test_pick_takes_openai_while_both_windows_have_room(self):
        self.serve_codex(five=99.9, week=99.9)
        code, out, err = self.pick_sol()
        self.assertEqual((code, out, err), (0, "openai/gpt-6.1-sol\n", ""))

    def test_pick_reads_the_codex_meter_once_for_the_first_openai_entry(self):
        self.serve_codex(five=100)
        self.go_meter = lambda: self.go_status()
        self.pick_sol()
        self.assertEqual(self.codex_meter_calls, 1)

    def test_pick_does_not_read_the_codex_meter_without_an_openai_entry(self):
        self.serve_codex(five=100)
        self.assertEqual(self.pick("dcfs-implementer")[:2],
                         (0, "pa/mid#medium\n"))
        self.assertEqual(self.codex_meter_calls, 0)

    def test_pick_does_not_read_the_codex_meter_for_a_go_entry(self):
        self.serve_codex(five=100)
        self.serve(self.go_status())
        self.pick_go()
        self.assertEqual(self.codex_meter_calls, 0)

    def test_a_mark_still_skips_openai_without_reading_the_meter(self):
        self.serve_codex()
        self.mark("openai", "cleared", "usage limit")
        self.go_meter = lambda: self.go_status()
        code, out, err = self.pick_sol()
        self.assertEqual((code, out), (0, "opencode-go/glm#high\n"))
        self.assertEqual(self.codex_meter_calls, 0)

    def test_pick_goes_by_the_marks_when_the_codex_meter_fails(self):
        def fail():
            raise codex_meter.CodexMeterError("wham usage: HTTP 503")

        self.codex_meter = fail
        code, out, err = self.pick_sol()
        self.assertEqual((code, out), (0, "openai/gpt-6.1-sol\n"))
        self.assertEqual(
            err,
            "pick: cannot read the ChatGPT Plus meter, not checking its "
            "windows: wham usage: HTTP 503\n")

    def test_a_failing_codex_meter_is_read_and_said_once(self):
        calls = []

        def fail():
            calls.append(1)
            raise codex_meter.CodexMeterError("wham usage: HTTP 503")

        self.codex_meter = fail
        chains = self.write_chains(
            '[dcfs-implementer]\nmodels = ["openai/a", "openai/b"]\n'
            'non_deciding = ["openai/c"]\n')
        self.mark("openai/a")
        code, out, err = self.run_tool(
            "pick", "dcfs-implementer", chains=chains)
        self.assertEqual((code, out), (0, "openai/b\nnon-deciding openai/c\n"))
        self.assertEqual(len(calls), 1)
        self.assertEqual(err.count("cannot read the ChatGPT Plus meter"), 1)

    def test_a_codex_meter_that_fails_otherwise_says_only_the_type(self):
        def broken():
            raise ValueError("Invalid header value b'Bearer SECRET'")

        self.codex_meter = broken
        code, out, err = self.pick_sol()
        self.assertEqual((code, out), (0, "openai/gpt-6.1-sol\n"))
        self.assertIn("not checking its windows: ValueError\n", err)
        self.assertNotIn("SECRET", err)

    def test_from_error_usage_limit_marks_openai_until_the_reset(self):
        # The refusal names no window: the mark runs to the reset of the
        # window that is used up, the later one when both are.
        for five, week, until in ((100, 1, self.FIVE_RESET),
                                  (6, 100, self.WEEK_RESET),
                                  (100, 100, self.WEEK_RESET)):
            with self.subTest(five=five, week=week):
                self.serve_codex(five=five, week=week)
                code, out, _ = self.run_tool(
                    "from-error", "--model", "openai/gpt-6.1-sol",
                    "opencode error provider.quota: The usage limit has been "
                    "reached")
                self.assertEqual(code, 0)
                self.assertEqual(
                    out, "exhausted openai until %s: ChatGPT usage limit "
                    "reached\n" % until)

    def test_from_error_usage_limit_with_an_unreadable_meter_waits_five_hours(
            self):
        def refused():
            raise codex_meter.CodexMeterError("wham usage: HTTP 503")

        def broken():
            raise ValueError("Invalid header value b'Bearer SECRET'")

        for reader in (refused, broken):
            with self.subTest(reader=reader.__name__):
                self.codex_meter = reader
                code, out, _ = self.run_tool(
                    "from-error", "--model", "openai/gpt-6.1-sol",
                    "The usage limit has been reached")
                self.assertEqual(code, 0)
                self.assertEqual(
                    out, "exhausted openai until 2026-10-21T17:00:00Z: "
                    "ChatGPT usage limit reached\n")
                self.assertNotIn("SECRET", out)

    def test_classify_error_without_a_reader_waits_five_hours(self):
        # The caller that passes none: classify_error called directly, as a
        # script importing model_chain would; main always passes a reader.
        found = model_chain.classify_error(
            "The usage limit has been reached", NOW)
        self.assertEqual(
            found.until, NOW + datetime.timedelta(hours=5))

    def test_from_error_reads_the_codex_meter_only_for_its_text(self):
        self.serve_codex(five=100)
        self.run_tool("from-error", "--model", "pa/mid#medium", "HTTP 429")
        self.assertEqual(self.codex_meter_calls, 0)
        self.run_tool("from-error", "--model", "openai/gpt-6.1-sol",
                      "The usage limit has been reached")
        self.assertEqual(self.codex_meter_calls, 1)

    def test_pick_skips_openai_after_from_error_marked_it(self):
        self.serve_codex(five=100)
        self.go_meter = lambda: self.go_status()
        self.run_tool("from-error", "--model", "openai/gpt-6.1-sol",
                      "The usage limit has been reached")
        code, out, err = self.pick_sol()
        self.assertEqual((code, out), (0, "opencode-go/glm#high\n"))
        self.assertIn("openai/gpt-6.1-sol (openai until %s" % self.FIVE_RESET,
                      err)


# A role with tiers is chosen by loss: `price x per_merge` pool points a
# merged step, or 0 on a free pool or a surplus, plus tier_penalty for each
# tier below the best available one.
TIERED_CHAINS = """\
[providers]
free-host = "free"

[dcfs-implementer]
models = ["pa/mid#medium", "pb/large#medium", "pc/big#medium"]
tiers = [0, 0, 1]
tier_penalty = 2.0

[dcfs-reviewer]
models = ["pa/big#high", "pb/large#high"]
non_deciding = ["free-host/free-model"]
tiers = [0, 0]
tier_penalty = 2.0

[dcfs-protocol]
models = ["pa/big#high", "pb/large#high"]

[survey]
models = ["opencode-go/kimi#high", "pa/small#medium"]
tiers = [0, 0]
tier_penalty = 2.0
"""

COST_PLAN_NOW = "2026-10-21T11:55:00Z"


def facts(price, per_merge, pool="Some week", **extra):
    """What the dashboard's plan caches for one entry of one role."""
    found = {
        "pool": pool, "price": price, "price_unit": "pp per pp",
        "price_why": None, "per_merge": per_merge, "per_merge_unit": "pp",
        "merged_steps": 4, "per_merge_why": None,
    }
    found.update(extra)
    return found


class CostPickTest(unittest.TestCase):
    """`pick` of a role with tiers, over the dashboard's cached cost data."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = tmp.name
        self.state = os.path.join(self.dir, "availability.json")
        self.costs = os.path.join(self.dir, "state.json")
        self.chains = self.write(os.path.join(self.dir, "chains.toml"),
                                 TIERED_CHAINS)
        self.go_meter = None
        # Admission's view of each entry (admission.pick_view): none
        # refused, no window or service known, unless a test says.
        self.views = {}
        self.asked = []

    def admission_view(self, entries):
        self.asked.append(list(entries))
        return {e: self.views.get(e, {}) for e in entries}

    def write(self, path, text):
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)
        return path

    def write_costs(self, by_role, **plan):
        """The dashboard's state.json with the given facts, {role: {entry:
        facts}}."""
        plan.setdefault("now", COST_PLAN_NOW)
        plan["facts"] = by_role
        self.write(self.costs, json.dumps(
            {"generated": COST_PLAN_NOW, "stale": [], "plan": plan}))

    def implementer(self, mid, large, big):
        self.write_costs({"dcfs-implementer": {
            "pa/mid#medium": mid, "pb/large#medium": large,
            "pc/big#medium": big}})

    def run_tool(self, *args, environ=None, costs=True, admission_view=None):
        out, err = io.StringIO(), io.StringIO()
        flags = ["--chains", self.chains, "--state", self.state]
        if costs:
            flags += ["--dashboard-state", self.costs]
        code = model_chain.main(
            flags + list(args), stdout=out, stderr=err,
            clock=lambda: NOW, environ=environ or {},
            go_meter=self.go_meter, admission_view=admission_view
            if admission_view is not None else self.admission_view)
        return code, out.getvalue(), err.getvalue()

    def pick(self, role="dcfs-implementer", *flags):
        return self.run_tool("pick", role, *flags)

    def mark(self, target):
        code, _, _ = self.run_tool(
            "exhausted", target, "--until", "cleared", "--reason", "test")
        self.assertEqual(code, 0)

    # the choice

    def test_a_cheap_expiring_pool_beats_a_scarce_one_at_the_same_tier(self):
        self.implementer(facts(1.0, 3.0), facts(0.0, 3.0), facts(0.0, 3.0))
        self.assertEqual(self.pick(), (0, "pb/large#medium\n", ""))

    def test_a_lower_tier_wins_when_the_price_gap_exceeds_the_penalty(self):
        # The tier-0 entries cost 3 points; the tier-1 entry 0.2 x 3 + 2.
        self.implementer(facts(1.0, 3.0), facts(1.0, 3.0), facts(0.2, 3.0))
        code, out, err = self.pick()
        self.assertEqual((code, out), (0, "pc/big#medium\n"))
        # A pick never goes down a tier silently.
        self.assertEqual(
            err, "pick: stepped down from tier 0 (pa/mid#medium, total 3.00) "
            "to tier 1 (pc/big#medium, total 2.60): the loss saved is more "
            "than the penalty\n")

    def test_a_lower_tier_loses_when_the_gap_is_less_than_the_penalty(self):
        # The tier-0 entries cost 0.6 x 3 = 1.8; the tier-1 entry 0 + 2.
        self.implementer(facts(0.6, 3.0), facts(0.6, 3.0), facts(0.0, 3.0))
        self.assertEqual(self.pick(), (0, "pa/mid#medium\n", ""))

    def test_an_entry_with_no_price_ranks_after_a_measured_one(self):
        # Brooks's case (F965): an unmeasured first entry was chosen and no
        # later entry compared with it; admission then deferred it.
        self.implementer(
            facts(None, 3.0, price_why="no reading of the pool"),
            facts(0.0, 3.0), facts(0.0, 3.0))
        self.assertEqual(self.pick(), (0, "pb/large#medium\n", ""))

    def test_an_entry_with_no_merged_step_ranks_after_a_measured_one(self):
        self.implementer(
            facts(0.5, None, merged_steps=0, per_merge_why="no merged step"),
            facts(0.5, 3.0), facts(0.0, 3.0))
        code, out, _ = self.pick()
        self.assertEqual((code, out), (0, "pb/large#medium\n"))

    def test_an_entry_the_cost_data_does_not_list_is_unmeasured(self):
        self.write_costs({"dcfs-implementer": {
            "pb/large#medium": facts(0.5, 3.0)}})
        self.assertEqual(self.pick(), (0, "pb/large#medium\n", ""))

    def test_a_surplus_that_would_expire_beats_a_cheaper_pool(self):
        self.implementer(facts(0.2, 3.0, surplus=False),
                         facts(0.9, 3.0, surplus=True), facts(0.0, 3.0))
        self.assertEqual(self.pick(), (0, "pb/large#medium\n", ""))

    def test_an_entry_admission_refuses_now_ranks_last(self):
        self.implementer(facts(0.5, 3.0), facts(0.0, 3.0), facts(0.0, 3.0))
        self.views["pb/large#medium"] = {
            "refused": "ChatGPT Plus week is at its ceiling"}
        code, out, err = self.pick()
        # pa costs 1.5 against pc's 0 + 2.
        self.assertEqual((code, out), (0, "pa/mid#medium\n"))
        self.assertEqual(
            err, "pick: ranked last: pb/large#medium (admission refuses it "
            "now: ChatGPT Plus week is at its ceiling)\n")

    def test_admission_is_asked_of_the_available_entries_only(self):
        self.implementer(facts(0.5, 3.0), facts(0.0, 3.0), facts(0.0, 3.0))
        self.mark("pb/large#medium")
        self.pick()
        self.assertEqual(self.asked, [["pa/mid#medium", "pc/big#medium"]])

    def test_the_window_that_ends_first_wins_a_tie(self):
        self.implementer(facts(0.0, 3.0), facts(0.0, 3.0), facts(0.0, 3.0))
        self.views["pb/large#medium"] = {"window_end": "2026-10-22T00:00:00Z"}
        self.views["pa/mid#medium"] = {"window_end": "2026-10-25T00:00:00Z"}
        self.assertEqual(self.pick(), (0, "pb/large#medium\n", ""))

    def test_an_admission_with_no_answer_is_said_and_the_pick_goes_on(self):
        self.implementer(facts(0.5, 3.0), facts(0.0, 3.0), facts(0.0, 3.0))

        def broken(entries):
            raise model_chain.ChainError("cannot read the pools file")
        code, out, err = self.run_tool(
            "pick", "dcfs-implementer", admission_view=broken)
        self.assertEqual((code, out), (0, "pb/large#medium\n"))
        self.assertEqual(
            err, "pick: admission gave no answer (cannot read the pools "
            "file); no entry is ranked last for a refusal\n")


    def test_a_foreman_not_yet_admitted_fills_no_pool_in_the_view(self):
        """formal/admission_one_slot.tla, Limit 1 (F1260).

        The pick's view counts a foreman only through the open
        reservation it holds or carries: one that holds and carries
        none, not yet admitted or deferring, leaves the pool's one
        slot free."""
        home = os.path.join(self.dir, "home")
        os.makedirs(home)
        pools = self.write(os.path.join(self.dir, "pools.toml"),
                           '[[pool]]\nname = "PB"\nkind = "session"\n'
                           'providers = ["pb"]\nwindow_seconds = 0\n'
                           'concurrency = 1\n')
        proc = os.path.join(self.dir, "proc")
        os.makedirs(os.path.join(proc, "4242"))
        self.write(os.path.join(proc, "4242", "cmdline"),
                   "python3\0foreman.py\0--model\0pb/large\0")
        view = model_chain.default_admission_view(
            {"HOME": home, "DCFS_POOLS": pools}, NOW, proc_root=proc)
        self.assertIsNone(view(["pb/large#medium"])["pb/large#medium"][
            "refused"])

    def test_a_foreman_holding_an_open_key_fills_the_pool_in_the_view(self):
        """The pick's view counts the holder of an open key (F1260).

        The foreman carries no --reservation-id; it is the holder, by pid
        and start time, of a key open in the ledger under HOME, so the
        pool's one slot is full."""
        home = os.path.join(self.dir, "home")
        os.makedirs(os.path.join(home, ".cache", "dcfs"))
        self.write(os.path.join(home, ".cache", "dcfs",
                                "admission_reservations.json"),
                   json.dumps({"version": 1, "breaches": {},
                               "reservations": {"held": {
                                   "owner": "o", "provider": "pb",
                                   "created_at": "2026-11-28T00:00:00+00:00",
                                   "charges": {}, "kind": "launch",
                                   "slot_pools": ["PB"],
                                   "holder": {"pid": 4242,
                                              "start_time": "777"}}}}))
        pools = self.write(os.path.join(self.dir, "pools.toml"),
                           '[[pool]]\nname = "PB"\nkind = "session"\n'
                           'providers = ["pb"]\nwindow_seconds = 0\n'
                           'concurrency = 1\n')
        proc = os.path.join(self.dir, "proc")
        os.makedirs(os.path.join(proc, "4242"))
        self.write(os.path.join(proc, "4242", "cmdline"),
                   "python3\0foreman.py\0--model\0pb/large\0")
        self.write(os.path.join(proc, "4242", "stat"),
                   "4242 (python3) S %s 777\n" % " ".join(["0"] * 18))
        view = model_chain.default_admission_view(
            {"HOME": home, "DCFS_POOLS": pools}, NOW, proc_root=proc)
        self.assertIn("concurrency limit", view(["pb/large#medium"])[
            "pb/large#medium"]["refused"])

    def api_home(self):
        """A HOME, and a pools file with no pool of the API route."""
        home = os.path.join(self.dir, "home")
        os.makedirs(os.path.join(home, ".config", "dcfs"))
        os.makedirs(os.path.join(home, ".cache", "dcfs"))
        pools = self.write(os.path.join(self.dir, "pools.toml"),
                           '[[pool]]\nname = "PB"\nkind = "session"\n'
                           'providers = ["pb"]\nwindow_seconds = 0\n')
        return home, {"HOME": home, "DCFS_POOLS": pools}

    def test_the_view_asks_the_api_route_under_the_home_given(self):
        home, environ = self.api_home()
        view = model_chain.default_admission_view(environ, NOW)

        refused = view(["api/claude-opus-5-5"])["api/claude-opus-5-5"][
            "refused"]

        self.assertIn(
            os.path.join(home, ".config", "dcfs", "anthropic.key"), refused)

    def test_the_view_asks_the_api_route_at_the_time_given(self):
        # The credit's window holds NOW and ends a day later, so that the
        # route refuses at any time a test runs and admits at NOW.
        home, environ = self.api_home()
        self.write(os.path.join(home, ".config", "dcfs", "anthropic.key"),
                   "not a key\n")
        day = datetime.timedelta(days=1)
        api_credit.record_reading(
            os.path.join(home, ".cache", "dcfs",
                         "anthropic_api_ledger.jsonl"),
            NOW - day, NOW + day, 100_000_000, NOW - day)
        view = model_chain.default_admission_view(environ, NOW)

        with mock.patch.object(api_credit, "LAG_SETTLE_MEASURED",
                               "2026-11-09"):
            refused = view(["api/claude-opus-5-5"])["api/claude-opus-5-5"][
                "refused"]

        self.assertIsNone(refused)

    def test_a_bad_window_length_is_no_answer_to_the_pick(self):
        # admission.read_pools refuses it, so pick_view never weighs a
        # pool whose window_seconds = false would pass as zero-length.
        self.implementer(facts(0.5, 3.0), facts(0.0, 3.0), facts(0.0, 3.0))
        home = os.path.join(self.dir, "home")
        os.makedirs(home)
        pools = self.write(os.path.join(self.dir, "pools.toml"),
                           '[[pool]]\nname = "PB week"\nkind = "weekly"\n'
                           'providers = ["pb"]\nwindow_seconds = false\n')
        view = model_chain.default_admission_view(
            {"HOME": home, "DCFS_POOLS": pools}, NOW)
        code, out, err = self.run_tool(
            "pick", "dcfs-implementer", admission_view=view)
        self.assertEqual((code, out), (0, "pb/large#medium\n"))
        self.assertIn("pick: admission gave no answer", err)
        self.assertIn("window_seconds", err)

    def test_unmeasured_entries_do_not_stop_the_measured_ones_comparing(self):
        self.implementer(facts(1.0, 3.0), {"price": None}, facts(0.0, 3.0))
        code, out, err = self.pick()
        self.assertEqual((code, out), (0, "pc/big#medium\n"))
        self.assertIn("pick: stepped down from tier 0", err)

    # what stays as it was

    def test_a_role_without_tiers_is_chosen_by_order_as_before(self):
        self.write_costs({"dcfs-protocol": {
            "pa/big#high": facts(1.0, 3.0),
            "pb/large#high": facts(0.0, 3.0)}})
        self.assertEqual(self.pick("dcfs-protocol"),
                         (0, "pa/big#high\n", ""))

    def test_a_role_without_tiers_does_not_need_the_cost_data(self):
        self.write(self.costs, "not json")
        self.assertEqual(self.pick("dcfs-protocol"),
                         (0, "pa/big#high\n", ""))
        code, out, err = self.run_tool("pick", "dcfs-protocol", costs=False)
        self.assertEqual((code, out, err), (0, "pa/big#high\n", ""))

    def test_the_output_is_the_entry_then_the_non_deciding_ones(self):
        self.write_costs({"dcfs-reviewer": {
            "pa/big#high": facts(1.0, 3.0), "pb/large#high": facts(0.0, 3.0)}})
        self.assertEqual(
            self.pick("dcfs-reviewer"),
            (0, "pb/large#high\nnon-deciding free-host/free-model\n", ""))

    def test_an_exhausted_entry_is_not_chosen_however_cheap(self):
        self.implementer(facts(1.0, 3.0), facts(0.0, 3.0), facts(0.0, 3.0))
        self.mark("pb/large#medium")
        code, out, err = self.pick()
        self.assertEqual((code, out), (0, "pc/big#medium\n"))
        self.assertEqual(
            err.splitlines()[0], "pick: skipped pb/large#medium "
            "(pb/large#medium until cleared (test))")

    def test_a_provider_mark_excludes_all_its_entries(self):
        self.implementer(facts(1.0, 3.0), facts(0.0, 3.0), facts(0.9, 3.0))
        self.mark("pb")
        self.assertEqual(self.pick()[:2], (0, "pa/mid#medium\n"))

    def test_a_chain_exhausted_is_still_exit_3_with_its_message(self):
        self.implementer(facts(1.0, 3.0), facts(0.0, 3.0), facts(0.0, 3.0))
        for provider in ("pa", "pb", "pc"):
            self.mark(provider)
        code, out, err = self.pick()
        self.assertEqual((code, out), (3, ""))
        self.assertIn("every model in its chain is exhausted", err)

    def test_a_go_entry_with_its_window_used_up_is_not_chosen(self):
        self.write_costs({"survey": {
            "opencode-go/kimi#high": facts(0.0, 3.0),
            "pa/small#medium": facts(1.0, 3.0)}})
        status = json.loads(read_testdata("opencode_go_status.json"))
        meter = status["access"]["meters"]["week"]
        meter["usedMicroCents"] = meter["limitMicroCents"]
        self.go_meter = lambda: opencode_go.parse_status(json.dumps(status))
        code, out, err = self.pick("survey")
        self.assertEqual((code, out), (0, "pa/small#medium\n"))
        self.assertIn("pick: skipped opencode-go/kimi#high (opencode-go week "
                      "window used up", err)

    def test_the_go_meter_is_read_once_for_the_whole_chain(self):
        self.write_costs({"survey": {
            "opencode-go/kimi#high": facts(0.0, 3.0),
            "pa/small#medium": facts(1.0, 3.0)}})
        reads = []
        status = opencode_go.parse_status(read_testdata(
            "opencode_go_status.json"))
        self.go_meter = lambda: reads.append(1) or status
        code, out, _ = self.pick("survey")
        self.assertEqual((code, out), (0, "opencode-go/kimi#high\n"))
        self.assertEqual(len(reads), 1)

    # missing or damaged cost data

    def assert_falls_back(self, said):
        code, out, err = self.pick()
        self.assertEqual((code, out), (0, "pa/mid#medium\n"))
        self.assertIn("pick: no cost data", err)
        self.assertIn(said, err)
        self.assertIn("every entry's loss is unknown", err)
        self.assertEqual(err.count("\n"), 1, err)

    def test_a_missing_state_file_is_said_and_the_pick_still_names_one(self):
        self.assert_falls_back(self.costs)

    def test_a_corrupt_state_file_is_said_and_the_pick_still_names_one(self):
        self.write(self.costs, "{not json")
        self.assert_falls_back(self.costs)

    def test_a_state_file_of_another_shape_is_said(self):
        self.write(self.costs, json.dumps([1, 2]))
        self.assert_falls_back("plan")

    def test_a_state_without_the_facts_of_the_role_is_said(self):
        self.write_costs({"survey": {}})
        self.assert_falls_back("dcfs-implementer")

    def test_a_state_whose_plan_section_is_stale_is_not_used(self):
        self.implementer(facts(1.0, 3.0), facts(0.0, 3.0), facts(0.0, 3.0))
        with open(self.costs, encoding="utf-8") as f:
            state = json.load(f)
        state["stale"] = ["plan"]
        self.write(self.costs, json.dumps(state))
        self.assert_falls_back("stale")

    def test_damaged_figures_of_one_entry_leave_only_it_unmeasured(self):
        self.implementer(
            facts("cheap", 3.0), facts(0.5, 3.0), facts(0.0, 3.0))
        code, out, err = self.pick()
        self.assertEqual((code, out, err), (0, "pb/large#medium\n", ""))

    def test_a_boolean_is_not_a_figure(self):
        self.implementer(facts(True, 3.0), facts(0.5, 3.0), facts(0.0, 3.0))
        self.assertEqual(self.pick()[:2], (0, "pb/large#medium\n"))

    def test_the_default_state_is_in_the_dashboard_directory(self):
        self.implementer(facts(1.0, 3.0), facts(0.0, 3.0), facts(0.0, 3.0))
        os.makedirs(os.path.join(self.dir, "dash"))
        os.replace(self.costs, os.path.join(self.dir, "dash", "state.json"))
        code, out, err = self.run_tool(
            "pick", "dcfs-implementer", costs=False,
            environ={"DCFS_DASHBOARD_DIR": os.path.join(self.dir, "dash")})
        self.assertEqual((code, out, err), (0, "pb/large#medium\n", ""))

    def test_the_default_state_without_the_variable_is_under_home(self):
        self.implementer(facts(1.0, 3.0), facts(0.0, 3.0), facts(0.0, 3.0))
        home = os.path.join(self.dir, "home", ".cache", "dcfs-dashboard")
        os.makedirs(home)
        os.replace(self.costs, os.path.join(home, "state.json"))
        code, out, _ = self.run_tool(
            "pick", "dcfs-implementer", costs=False,
            environ={"HOME": os.path.join(self.dir, "home")})
        self.assertEqual((code, out), (0, "pb/large#medium\n"))

    # --explain

    def test_explain_follows_the_entry_with_each_candidates_figures(self):
        self.implementer(facts(1.0, 3.0, pool="Claude week"),
                         facts(0.0, 3.0, pool="OpenCode Go week"),
                         facts(0.2, 4.0))
        code, out, err = self.pick("dcfs-implementer", "--explain")
        self.assertEqual((code, err), (0, ""))
        lines = out.splitlines()
        self.assertEqual(lines[0], "pb/large#medium")
        self.assertIn(
            "  pa/mid#medium: tier 0, Claude week, price 1.00, per merge "
            "3.00 pp, cost 3.00, loss 3.00, penalty 0.00, total 3.00", lines)
        self.assertIn(
            "  pb/large#medium: tier 0, OpenCode Go week, price 0.00, per "
            "merge 3.00 pp, cost 0.00, loss 0.00, penalty 0.00, total 0.00",
            lines)
        self.assertIn(
            "  pc/big#medium: tier 1, Some week, price 0.20, per merge "
            "4.00 pp, cost 0.80, loss 0.80, penalty 2.00, total 2.80", lines)

    def test_explain_says_why_the_winner_won(self):
        self.implementer(facts(1.0, 3.0), facts(0.0, 3.0), facts(0.2, 4.0))
        _, out, _ = self.pick("dcfs-implementer", "--explain")
        chosen = [l for l in out.splitlines() if l.startswith("  chosen ")]
        self.assertEqual(len(chosen), 1)
        self.assertIn("pb/large#medium: lowest total 0.00", chosen[0])

    def test_explain_names_the_penalty_and_where_the_data_is_from(self):
        self.implementer(facts(1.0, 3.0), facts(0.0, 3.0), facts(0.2, 4.0))
        _, out, _ = self.pick("dcfs-implementer", "--explain")
        self.assertIn("tier penalty 2.00 pp", out)
        self.assertIn(COST_PLAN_NOW, out)

    def test_explain_names_what_was_left_out_and_why(self):
        self.implementer(facts(1.0, 3.0), facts(0.0, 3.0), facts(0.2, 4.0))
        self.mark("pb/large#medium")
        _, out, _ = self.pick("dcfs-implementer", "--explain")
        self.assertIn("  pb/large#medium: excluded (pb/large#medium until "
                      "cleared (test))", out)

    def test_explain_with_only_has_no_line_for_an_entry_left_out(self):
        self.implementer(facts(1.0, 3.0), facts(0.0, 3.0), facts(0.2, 4.0))
        code, out, err = self.pick(
            "dcfs-implementer", "--explain", "--only", "pa/mid#medium")
        self.assertEqual((code, err), (0, ""))
        self.assertEqual(out.splitlines()[0], "pa/mid#medium")
        self.assertNotIn("pb/large#medium", out)

    def test_explain_says_what_is_unmeasured(self):
        self.implementer(
            facts(None, 3.0, price_why="no reading of the pool"),
            facts(0.0, None, per_merge_why="no merged step"),
            facts(0.2, 4.0))
        code, out, _ = self.pick("dcfs-implementer", "--explain")
        # pb's pool is free: it loses nothing, whatever a merge costs.
        self.assertEqual(out.splitlines()[0], "pb/large#medium")
        self.assertIn("price unmeasured (no reading of the pool)", out)
        self.assertIn("per merge unmeasured (no merged step)", out)
        self.assertIn("total unmeasured", out)

    def test_explain_of_a_role_without_tiers_says_it_is_the_order(self):
        self.write_costs({"dcfs-protocol": {
            "pa/big#high": facts(1.0, 3.0),
            "pb/large#high": facts(0.0, 3.0)}})
        code, out, err = self.pick("dcfs-protocol", "--explain")
        self.assertEqual((code, err), (0, ""))
        self.assertEqual(out.splitlines()[0], "pa/big#high")
        self.assertIn("declares no tiers", out)
        self.assertIn("  pb/large#high: tier -, Some week, price 0.00, per "
                      "merge 3.00 pp, cost 0.00, loss 0.00, penalty -, total -",
                      out)

    def test_explain_without_cost_data_still_explains_the_order(self):
        code, out, err = self.pick("dcfs-implementer", "--explain")
        self.assertEqual(code, 0)
        self.assertEqual(out.splitlines()[0], "pa/mid#medium")
        self.assertIn("no cost data", err)
        self.assertIn("price unmeasured", out)

    def test_explain_keeps_the_non_deciding_lines_before_it(self):
        self.write_costs({"dcfs-reviewer": {
            "pa/big#high": facts(1.0, 3.0), "pb/large#high": facts(0.0, 3.0)}})
        _, out, _ = self.pick("dcfs-reviewer", "--explain")
        self.assertEqual(out.splitlines()[:2], [
            "pb/large#high", "non-deciding free-host/free-model"])

    def test_explain_exhausted_is_still_exit_3(self):
        for provider in ("pa", "pb", "pc"):
            self.mark(provider)
        code, out, err = self.pick("dcfs-implementer", "--explain")
        self.assertEqual((code, out), (3, ""))
        self.assertIn("every model in its chain is exhausted", err)


class ChainTiersTest(unittest.TestCase):
    """`tiers` and `tier_penalty` in the chain file."""

    def parse(self, text):
        return model_chain.parse_chains(text, "chains.toml")

    def role(self, extra, models='["a/b#c", "d/e#f", "g/h#i"]'):
        return "[dcfs-implementer]\nmodels = %s\n%s" % (models, extra)

    def assert_rejected(self, text, *expected):
        with self.assertRaises(model_chain.ChainError) as caught:
            self.parse(text)
        for want in expected:
            self.assertIn(want, str(caught.exception))

    def test_a_chain_without_tiers_has_none_and_no_penalty(self):
        role = self.parse(self.role("")).roles["dcfs-implementer"]
        self.assertEqual((role.tiers, role.tier_penalty), (None, None))

    def test_tiers_and_a_penalty_are_kept_with_the_role(self):
        role = self.parse(self.role(
            "tiers = [0, 0, 2]\ntier_penalty = 1.5\n")).roles[
                "dcfs-implementer"]
        self.assertEqual(role.tiers, (0, 0, 2))
        self.assertEqual(role.tier_penalty, 1.5)

    def test_an_integer_penalty_is_a_number(self):
        role = self.parse(self.role(
            "tiers = [0, 1, 1]\ntier_penalty = 3\n")).roles[
                "dcfs-implementer"]
        self.assertEqual(role.tier_penalty, 3)

    def test_tiers_must_be_one_per_model(self):
        self.assert_rejected(
            self.role("tiers = [0, 1]\ntier_penalty = 1\n"),
            "chains.toml:3:", "[dcfs-implementer] tiers", "3 models")

    def test_tiers_must_be_whole_numbers_from_zero(self):
        for bad in ("[0, 1.5, 2]", '[0, "a", 2]', "[0, -1, 2]",
                    "[true, 1, 2]", "5"):
            with self.subTest(bad=bad):
                self.assert_rejected(
                    self.role("tiers = %s\ntier_penalty = 1\n" % bad),
                    "chains.toml:3:", "[dcfs-implementer] tiers")

    def test_tiers_never_improve_down_the_chain(self):
        self.assert_rejected(
            self.role("tiers = [1, 0, 1]\ntier_penalty = 1\n"),
            "chains.toml:3:", "[dcfs-implementer] tiers",
            "chain order is the order of fit")

    def test_tiers_need_a_penalty(self):
        self.assert_rejected(
            self.role("tiers = [0, 0, 1]\n"),
            "chains.toml:3:", "tiers needs tier_penalty")

    def test_a_penalty_needs_tiers(self):
        self.assert_rejected(
            self.role("tier_penalty = 1\n"),
            "chains.toml:3:", "tier_penalty needs tiers")

    def test_the_penalty_is_a_number_not_below_zero(self):
        for bad in ('"a"', "-1", "true", "[1]"):
            with self.subTest(bad=bad):
                self.assert_rejected(
                    self.role("tiers = [0, 0, 1]\ntier_penalty = %s\n"
                              % bad),
                    "chains.toml:4:", "[dcfs-implementer] tier_penalty")

    def test_non_deciding_entries_have_no_tiers(self):
        role = self.parse(self.role(
            'non_deciding = ["x/y#z"]\ntiers = [0, 0, 1]\n'
            "tier_penalty = 1\n")).roles["dcfs-implementer"]
        self.assertEqual(role.non_deciding, ("x/y#z",))
        self.assertEqual(role.tiers, (0, 0, 1))


RESERVE_CHAINS = """\
[dcfs-implementer]
models = ["opencode-go/glm#high", "pb/large#medium"]

[dcfs-reviewer]
models = ["opencode-go/kimi", "pb/large#high"]
non_deciding = ["opencode-go/flash"]

[dcfs-style-reviewer]
models = ["opencode-go/kimi", "pb/large#high"]

[dcfs-rules-reviewer]
models = ["opencode-go/kimi", "pb/large#high"]
"""


class ReserveMarkTest(unittest.TestCase):
    """A mark on a provider for the jobs that are not deciding reviews.

    foreman.py sets it when the Go reserve (cost_reserve.py) refuses a job:
    the chain falls through for every role but the deciding reviewers, who
    are the reason the reserve is kept.
    """

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = tmp.name
        seed = os.path.join(self.dir, "seed.toml")
        with open(seed, "w", encoding="utf-8") as f:
            f.write("")
        patch = mock.patch.object(model_chain, "config_seed", return_value=seed)
        patch.start()
        self.addCleanup(patch.stop)
        self.state = os.path.join(self.dir, "state.json")
        self.chains = os.path.join(self.dir, "chains.toml")
        with open(self.chains, "w", encoding="utf-8") as f:
            f.write(RESERVE_CHAINS)

    def run_tool(self, *args):
        out, err = io.StringIO(), io.StringIO()
        code = model_chain.main(
            ["--chains", self.chains, "--state", self.state, *args],
            stdout=out, stderr=err, clock=lambda: NOW, environ={},
            go_meter=lambda: GoOpen.status())
        return code, out.getvalue(), err.getvalue()

    def reserve(self, until="+2h"):
        code, out, _ = self.run_tool(
            "exhausted", "opencode-go", "--non-deciding-only", "--until",
            until, "--reason", "Go reserve")
        self.assertEqual(code, 0)
        return out

    def test_the_mark_is_said_to_hold_for_jobs_that_are_not_reviews(self):
        out = self.reserve()
        self.assertIn("opencode-go", out)
        self.assertIn("non-deciding", out)
        self.assertIn("2026-10-21T14:00:00Z", out)

    def test_a_job_that_is_not_a_deciding_review_falls_through(self):
        self.reserve()
        code, out, err = self.run_tool("pick", "dcfs-implementer")
        self.assertEqual((code, out), (0, "pb/large#medium\n"))
        self.assertIn("opencode-go/glm#high", err)
        self.assertIn("Go reserve", err)

    def test_a_deciding_reviewer_still_gets_the_provider(self):
        self.reserve()
        for role in model_chain.DECIDING_ROLES:
            code, out, _ = self.run_tool("pick", role)
            self.assertEqual((code, out.splitlines()[0]),
                             (0, "opencode-go/kimi"), role)

    def test_a_non_deciding_extra_of_a_reviewer_is_not_deciding(self):
        self.reserve()
        _, out, _ = self.run_tool("pick", "dcfs-reviewer")
        self.assertNotIn("non-deciding opencode-go/flash", out)

    def test_without_the_mark_the_extra_is_offered(self):
        _, out, _ = self.run_tool("pick", "dcfs-reviewer")
        self.assertIn("non-deciding opencode-go/flash", out)

    def test_a_whole_provider_mark_still_blocks_a_deciding_reviewer(self):
        self.run_tool("exhausted", "opencode-go", "--until", "+1h",
                      "--reason", "window used up")
        _, out, _ = self.run_tool("pick", "dcfs-reviewer")
        self.assertEqual(out, "pb/large#high\n")

    def test_the_mark_ends_at_its_time(self):
        self.reserve("2026-10-21T11:00:00Z")
        _, out, _ = self.run_tool("pick", "dcfs-implementer")
        self.assertEqual(out, "opencode-go/glm#high\n")

    def test_show_lists_the_models_as_exhausted_for_their_role(self):
        self.reserve()
        _, out, _ = self.run_tool("show")
        implementer = out.split("dcfs-implementer:")[1].split(
            "dcfs-reviewer:")[0]
        self.assertIn("exhausted", implementer.splitlines()[1])
        reviewer = out.split("dcfs-reviewer:")[1]
        self.assertIn("available", reviewer.splitlines()[1])

    def test_it_is_cleared_by_its_key(self):
        self.reserve()
        code, out, _ = self.run_tool("clear", "opencode-go@non-deciding")
        self.assertEqual((code, out), (0, "cleared opencode-go@non-deciding\n"))
        _, out, _ = self.run_tool("pick", "dcfs-implementer")
        self.assertEqual(out, "opencode-go/glm#high\n")

    def test_only_a_provider_can_carry_it(self):
        code, _, err = self.run_tool(
            "exhausted", "opencode-go/kimi", "--non-deciding-only",
            "--until", "+1h", "--reason", "x")
        self.assertEqual(code, 2)
        self.assertIn("--non-deciding-only", err)

    def test_the_deciding_roles_are_the_three_reviewers(self):
        self.assertEqual(
            model_chain.DECIDING_ROLES,
            ("dcfs-reviewer", "dcfs-style-reviewer", "dcfs-rules-reviewer"))

    def test_availability_asks_whether_the_job_is_deciding(self):
        self.reserve()
        avail = model_chain.Availability(self.state)
        self.assertIsNone(avail.blocking("opencode-go/kimi", NOW))
        self.assertIsNone(
            avail.blocking("opencode-go/kimi", NOW, deciding=True))
        key, _ = avail.blocking("opencode-go/kimi", NOW, deciding=False)
        self.assertEqual(key, "opencode-go@non-deciding")


class GoOpen:
    """A Go status with every window empty."""

    @staticmethod
    def status():
        when = datetime.datetime(2026, 10, 26, tzinfo=datetime.timezone.utc)
        return opencode_go.GoStatus(windows={
            name: opencode_go.Window(name, 0, 100, when, when)
            for name in ("fiveHour", "week", "month")})


class ForemanInteropTest(unittest.TestCase):
    """What `foreman-args` prints is what foreman's own parser and gate take.

    These pin behaviour both tools already have, so they cannot fail first.
    """

    def flags(self, entry):
        out = io.StringIO()
        code = model_chain.main(
            ["foreman-args", entry], stdout=out, stderr=io.StringIO()
        )
        self.assertEqual(code, 0, entry)
        return out.getvalue().split()

    def parsed(self, entry):
        """Returns the run_foreman keywords foreman.main reads from entry."""
        # A Claude entry is refused without a role or a pin (F1029): the
        # pin keeps what these tests assert, the flags foreman-args prints.
        argv = ["step", "/lane", "branch", "/prompt", "--lane-sandbox", "off",
                "--pin-model", "interop test", *self.flags(entry)]
        with mock.patch.object(
            foreman, "run_foreman", return_value=0
        ) as run, mock.patch.object(
            foreman, "refresh_dashboard"
        ), mock.patch.object(foreman, "wake_orchestrator"), \
                mock.patch.object(foreman, "start_sweep"), \
                mock.patch.object(foreman, "lane_argument_problem",
                                  return_value=None):  # no such lane (F465)
            self.assertEqual(foreman.main(argv), 0)
        return run.call_args.kwargs

    def test_foreman_takes_what_foreman_args_prints_for_max(self):
        got = self.parsed("max/claude-haiku-5-5#low")
        self.assertEqual(
            (got["backend"], got["model"], got["effort"]),
            ("claude", "claude-haiku-5-5", "low"),
        )

    def test_foreman_takes_what_foreman_args_prints_for_agy(self):
        got = self.parsed("agy/gemini-3.8-flash-high")
        self.assertEqual(
            (got["backend"], got["model"], got["effort"]),
            ("agy", "gemini-3.8-flash-high", None),
        )

    def test_foreman_takes_what_foreman_args_prints_for_opencode(self):
        got = self.parsed("opencode-go/kimi-k2.7-code#high")
        self.assertEqual(
            (got["backend"], got["model"], got["effort"]),
            ("opencode", "opencode-go/kimi-k2.7-code#high", None),
        )
        self.assertIsNone(foreman.paid_api_refusal(got["model"]))

    def test_foreman_takes_the_review_flags_of_a_chain_driven_dispatch(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        chains = os.path.join(tmp.name, "chains.toml")
        with open(chains, "w", encoding="utf-8") as f:
            f.write('[dcfs-reviewer]\nmodels = ["agy/gemini-3.8-flash-high"]\n')
        out = io.StringIO()
        code = model_chain.main(
            ["--chains", chains, "--state", os.path.join(tmp.name, "s.json"),
             "foreman-args", "max/claude-haiku-5-5#low",
             "--review", "dcfs-reviewer"],
            stdout=out, stderr=io.StringIO(),
        )
        self.assertEqual(code, 0)
        argv = ["step", "/lane", "branch", "/prompt", "--lane-sandbox", "off",
                "--pin-model", "interop test", *out.getvalue().split()]
        with mock.patch.object(
            foreman, "run_foreman", return_value=0
        ) as run, mock.patch.object(
            foreman, "refresh_dashboard"
        ), mock.patch.object(foreman, "wake_orchestrator"), \
                mock.patch.object(foreman, "start_sweep"), \
                mock.patch.object(foreman, "lane_argument_problem",
                                  return_value=None):  # no such lane (F465)
            self.assertEqual(foreman.main(argv), 0)
        got = run.call_args.kwargs
        self.assertEqual(
            (got["backend"], got["model"], got["review_model"]),
            ("claude", "claude-haiku-5-5", "gemini-3.8-flash-high"),
        )

    def test_foreman_refuses_an_anthropic_entry_through_its_own_gate(self):
        entry = "anthropic/claude-haiku-5-5#low"
        self.assertEqual(
            self.flags(entry),
            ["--backend", "opencode", "--model", entry],
        )
        got = self.parsed(entry)
        self.assertEqual(got["backend"], "opencode")
        self.assertIn("paid API", foreman.paid_api_refusal(got["model"]))


class EffortCapTest(unittest.TestCase):
    """No job runs above medium effort until a screen warrants it
    (docs/rules/process/model-choice.md): the checked-in chain seed and the
    `effort:` of every agent type, the dispatched jobs the cap bounds. A
    session's own effort is russ's and not checked; the local overlay is
    the machine's (until F1018 checks both against the screens)."""

    ABOVE_MEDIUM = ("high", "xhigh", "max")

    # (role, entry) or (agent file, effort) pairs a screen has warranted
    # above medium, each with the screen result that warrants it
    # (model-choice.md: failing at the next lower effort, passing at this
    # one). None has yet, until F1018 reads the screens instead of this
    # list.
    WARRANTED = frozenset()

    @staticmethod
    def effort(entry):
        """The effort an entry names: `#E` (max/ and OpenCode variants), or
        an agy model name's last word (gemini-4-hydrogen-medium); None for
        an entry that names none, which runs at the provider's default."""
        name, _, variant = entry.partition("#")
        if variant:
            return variant
        if name.startswith(model_chain.AGY_ROUTE + "/"):
            return name.rsplit("-", 1)[-1]
        return None

    def test_no_chain_entry_above_medium_unwarranted(self):
        with open(model_chain.config_seed("model_chains.toml"), "rb") as f:
            seed = tomllib.load(f)
        over = []
        for role, table in seed.items():
            if not isinstance(table, dict):
                continue
            for key, value in table.items():
                if not isinstance(value, list):
                    continue
                for entry in value:
                    if (isinstance(entry, str)
                            and self.effort(entry) in self.ABOVE_MEDIUM
                            and (role, entry) not in self.WARRANTED):
                        over.append(f"[{role}] {key}: {entry}")
        self.assertEqual(over, [], "above medium with no screen warranting "
                         "it (docs/rules/process/model-choice.md)")

    AGENTS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..",
                          "..", ".claude", "agents")

    @staticmethod
    def missing(agents):
        """The .md files beside the source of `agents`' first file that
        `agents` (a runfiles copy) lacks: a brief the test would not see."""
        names = sorted(n for n in os.listdir(agents) if n.endswith(".md"))
        source = os.path.dirname(os.path.realpath(
            os.path.join(agents, names[0])))
        return sorted(n for n in os.listdir(source)
                      if n.endswith(".md") and n not in names)

    def test_a_brief_missing_from_the_runfiles_is_caught(self):
        with tempfile.TemporaryDirectory() as root:
            source = os.path.join(root, "source")
            runfiles = os.path.join(root, "runfiles")
            os.makedirs(source)
            os.makedirs(runfiles)
            for name in ("dcfs-a.md", "dcfs-foo.md"):
                with open(os.path.join(source, name), "w",
                          encoding="utf-8") as f:
                    f.write("---\neffort: high\n---\n")
            os.symlink(os.path.join(source, "dcfs-a.md"),
                       os.path.join(runfiles, "dcfs-a.md"))
            self.assertEqual(self.missing(runfiles), ["dcfs-foo.md"])

    def test_every_brief_reaches_the_test(self):
        self.assertEqual(self.missing(self.AGENTS), [])

    def test_no_agent_type_above_medium_unwarranted(self):
        agents = self.AGENTS
        names = sorted(n for n in os.listdir(agents) if n.endswith(".md"))
        self.assertTrue(names)
        over = []
        for name in names:
            with open(os.path.join(agents, name), encoding="utf-8") as f:
                for line in f:
                    key, _, value = line.partition(":")
                    effort = value.strip()
                    if (key == "effort" and effort in self.ABOVE_MEDIUM
                            and (name, effort) not in self.WARRANTED):
                        over.append(f"{name}: effort: {effort}")
        self.assertEqual(over, [], "above medium with no screen warranting "
                         "it (docs/rules/process/model-choice.md)")


class CatalogueTest(unittest.TestCase):
    """`catalogue`: the models a provider offers that no chain entry
    or screen record names. Every source command goes through a fake runner;
    no test runs opencode or agy."""

    OPENCODE = ("opencode", "models")
    AGY = ("agy", "models")

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.dir = tmp.name
        empty = os.path.join(self.dir, "empty-seed")
        open(empty, "w", encoding="utf-8").close()
        patch = mock.patch.object(model_chain, "config_seed",
                                  return_value=empty)
        patch.start()
        self.addCleanup(patch.stop)
        self.chains = self.write("chains.toml", CHAINS)
        self.pools = self.write("pools.toml", (
            '[[pool]]\nname = "Pool A"\nkind = "weekly"\n'
            'providers = ["pa"]\n'))
        self.runs = os.path.join(self.dir, "runs")
        self.notes = os.path.join(self.dir, "notes")
        os.makedirs(self.runs)
        os.makedirs(self.notes)
        self.sources = {self.OPENCODE: (0, ""), self.AGY: (0, "")}
        self.calls = []

    def write(self, name, text):
        path = os.path.join(self.dir, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)
        return path

    def runner(self, argv):
        self.calls.append(tuple(argv))
        return self.sources[tuple(argv)]

    def catalogue(self, *args):
        out, err = io.StringIO(), io.StringIO()
        code = model_chain.main(
            ["--chains", self.chains, "catalogue", "--runs", self.runs,
             "--notes", self.notes, *args],
            stdout=out, stderr=err, clock=lambda: NOW,
            environ={"DCFS_POOLS": self.pools},
            catalogue_runner=self.runner)
        return code, out.getvalue(), err.getvalue()

    def test_lists_each_unscreened_model_sorted_with_pool_and_count(self):
        self.sources[self.OPENCODE] = (0, "pb/large\npa/zeta\npa/alpha\n"
                                       "pa/big\nnew/thing\n")
        code, out, err = self.catalogue()
        self.assertEqual(
            (code, out, err),
            (0, "new\tthing\tunknown\npa\talpha\tPool A\n"
             "pa\tzeta\tPool A\nunscreened: 3\n", ""))

    def test_reads_only_the_two_listing_commands(self):
        self.catalogue()
        self.assertEqual(sorted(self.calls), [self.AGY, self.OPENCODE])

    def test_openrouter_keeps_only_free_ids(self):
        self.sources[self.OPENCODE] = (
            0, "openrouter/a/m:free\nopenrouter/a/paid\n")
        _, out, _ = self.catalogue()
        self.assertEqual(
            out, "openrouter\ta/m:free\tunknown\nunscreened: 1\n")

    def test_agy_ids_are_the_first_column_and_the_route_is_the_provider(self):
        self.sources[self.AGY] = (
            0, "Fetching available models...\n"
               "gemini-9-high\tGemini 9 (High)\n")
        _, out, _ = self.catalogue()
        self.assertEqual(
            out, "agy\tgemini-9-high\tsubscription\nunscreened: 1\n")

    def test_claude_models_come_from_chains_and_aliases(self):
        self.chains = self.write("chains.toml", (
            '[dcfs-implementer]\nmodels = ["max/claude-haiku-5-5#low"]\n'))
        _, out, _ = self.catalogue()
        # haiku is covered by the chain's claude-haiku-5-5; the others are
        # not named anywhere.
        self.assertEqual(
            out, "max\topus\tsubscription\nmax\tsonnet\tsubscription\n"
                 "unscreened: 2\n")

    def test_a_screen_record_in_a_run_log_makes_a_model_known(self):
        self.write("runs/tag1/run.log",
                   "2026-11-16T10:00:00Z identity: pa/seen [8B; precision "
                   "q4; context 32768; effort high; route r]\n"
                   "2026-11-16T10:00:01Z u1 start a..b as c\n")
        self.sources[self.OPENCODE] = (0, "pa/seen\npa/other\n")
        _, out, _ = self.catalogue()
        self.assertEqual(out, "pa\tother\tPool A\nunscreened: 1\n")

    def test_a_model_screened_on_another_route_is_known_without_prefix(self):
        self.write("runs/t/run.log",
                   "2026-11-16T10:00:00Z identity: yubaba/gpt-6.1-sol#high "
                   "[unknown]\n")
        self.sources[self.OPENCODE] = (0, "openai/gpt-6.1-sol\n")
        _, out, _ = self.catalogue()
        self.assertEqual(out, "unscreened: 0\n")

    def test_speed_and_effort_suffixes_are_the_same_model(self):
        self.write("runs/t/run.log",
                   "2026-11-16T10:00:00Z identity: openai/gpt-6.1-sol#high "
                   "[unknown]\n")
        self.sources[self.OPENCODE] = (
            0, "openai/gpt-6.1-sol-fast\nopenai/gpt-6.1-sol-flex\n"
               "openai/gpt-6.1-sol-ultrafast\nopenai/gpt-6.1-terra-fast\n")
        _, out, _ = self.catalogue()
        self.assertEqual(
            out, "openai\tgpt-6.1-terra-fast\tunknown\nunscreened: 1\n")

    def test_score_table_ids_in_notes_make_models_known(self):
        self.write("notes/model-trial-2026-10-21/t1-scores.md",
                   "| model | recall |\n|---|---|\n| `pa/in-trial` | 4/5 |\n")
        self.write("notes/my-screen-2026-11-01.md",
                   "| model | recall |\n|---|---|\n| pa/in-screen | 1/5 |\n")
        self.write("notes/other.md", "| `pa/elsewhere` | 1 |\n")
        self.sources[self.OPENCODE] = (
            0, "pa/in-trial\npa/in-screen\npa/elsewhere\n")
        _, out, _ = self.catalogue()
        self.assertEqual(out, "pa\telsewhere\tPool A\nunscreened: 1\n")

    def test_an_excluded_model_is_not_reported_but_shown_on_request(self):
        excl = self.write(
            "excl.tsv",
            "# a comment\npa/tiny\tcontext 24000, shorter than the prompt\n")
        self.sources[self.OPENCODE] = (0, "pa/tiny\npa/other\n")
        _, out, _ = self.catalogue("--exclusions", excl)
        self.assertEqual(out, "pa\tother\tPool A\nunscreened: 1\n")
        _, out, _ = self.catalogue("--exclusions", excl, "--show-excluded")
        self.assertEqual(
            out, "pa\tother\tPool A\nunscreened: 1\n"
                 "excluded\tpa/tiny\tcontext 24000, shorter than the "
                 "prompt\n")

    def test_the_default_exclusions_sit_beside_the_chains_file(self):
        self.write("dcfs-model-catalogue-exclusions.tsv",
                   "pa/tiny\tno route\n")
        self.sources[self.OPENCODE] = (0, "pa/tiny\n")
        _, out, _ = self.catalogue()
        self.assertEqual(out, "unscreened: 0\n")

    def test_a_failing_source_is_reported_not_fatal(self):
        self.sources[self.OPENCODE] = (3, "pa/ignored\n")
        self.sources[self.AGY] = (127, "")
        code, out, _ = self.catalogue()
        self.assertEqual(
            (code, out),
            (0, "unreadable: opencode models (exit 3)\n"
                "unreadable: agy models (exit 127)\nunscreened: 0\n"))

    def test_a_missing_runs_tree_is_no_error(self):
        os.rmdir(self.runs)
        code, _, err = self.catalogue()
        self.assertEqual((code, err), (0, ""))

    def test_a_malformed_exclusion_row_exits_2_naming_the_line(self):
        excl = self.write("excl.tsv", "# c\npa/tiny with no reason\n")
        code, out, err = self.catalogue("--exclusions", excl)
        self.assertEqual((code, out), (2, ""))
        self.assertIn(f"{excl}:2: want MODEL<TAB>REASON", err)

    def test_an_exclusions_file_that_is_missing_exits_2(self):
        missing = os.path.join(self.dir, "no-such.tsv")
        code, out, err = self.catalogue("--exclusions", missing)
        self.assertEqual((code, out), (2, ""))
        self.assertIn("cannot read", err)

    def test_an_exclusions_file_that_is_not_utf8_exits_2(self):
        excl = os.path.join(self.dir, "latin1.tsv")
        with open(excl, "wb") as f:
            f.write(b"pa/x\t\xff\n")
        code, out, err = self.catalogue("--exclusions", excl)
        self.assertEqual((code, out), (2, ""))
        self.assertIn(f"cannot read {excl}", err)

    def test_unreadable_pools_are_noted_and_the_pool_falls_back(self):
        self.pools = os.path.join(self.dir, "no-such-pools.toml")
        self.sources[self.OPENCODE] = (0, "pa/other\n")
        code, out, err = self.catalogue()
        self.assertEqual(
            (code, out), (0, "pa\tother\tunknown\nunscreened: 1\n"))
        self.assertIn("pools unreadable", err)

    def test_entry_model_and_hold_arguments_in_a_run_log_are_known(self):
        self.write("runs/t/run.log",
                   "2026-11-16T10:00:00Z foreman --entry pa/by-entry#low\n"
                   "2026-11-16T10:00:01Z foreman --model=pa/by-model\n"
                   "2026-11-16T10:00:02Z hold pa/by-hold until tomorrow\n")
        self.sources[self.OPENCODE] = (
            0, "pa/by-entry\npa/by-model\npa/by-hold\npa/other\n")
        _, out, _ = self.catalogue()
        self.assertEqual(out, "pa\tother\tPool A\nunscreened: 1\n")

    def test_the_claude_aliases_are_skipped_without_a_max_route(self):
        code, out, _ = self.catalogue()
        self.assertEqual((code, out), (0, "unscreened: 0\n"))

    def test_opencode_lines_that_are_no_model_id_are_skipped(self):
        self.sources[self.OPENCODE] = (
            0, "no-slash\n/no-provider\nprovider/\nsome banner text/here\n"
               "pa/other\n")
        _, out, _ = self.catalogue()
        self.assertEqual(out, "pa\tother\tPool A\nunscreened: 1\n")

    def test_a_bad_argument_exits_2(self):
        code, _, _ = self.catalogue("--no-such-flag")
        self.assertEqual(code, 2)

    def test_agy_effort_ids_are_the_same_model(self):
        self.chains = self.write("chains.toml", (
            '[dcfs-implementer]\nmodels = ["agy/gemini-4-argon-medium"]\n'))
        self.write("runs/t/run.log",
                   "2026-11-16T10:00:00Z identity: max/claude-opus-5-5 "
                   "[unknown]\n")
        self.sources[self.AGY] = (
            0, "gemini-4-argon-high\tArgon (High)\n"
               "gemini-4-argon-low\tArgon (Low)\n"
               "claude-opus-5-5-high\tOpus (High)\n"
               "gemini-4-other-high\tOther (High)\n")
        _, out, _ = self.catalogue()
        self.assertEqual(
            out, "agy\tgemini-4-other-high\tsubscription\nunscreened: 1\n")

    def test_a_screen_record_naming_max_does_not_turn_the_aliases_on(self):
        self.write("runs/t/run.log",
                   "2026-11-16T10:00:00Z identity: max/claude-haiku-5-5 "
                   "[unknown]\n")
        code, out, _ = self.catalogue()
        self.assertEqual((code, out), (0, "unscreened: 0\n"))

    def test_an_agy_line_with_an_empty_id_is_skipped(self):
        self.sources[self.AGY] = (0, "\tNo id\ngemini-9-high\tGemini 9\n")
        _, out, _ = self.catalogue()
        self.assertEqual(
            out, "agy\tgemini-9-high\tsubscription\nunscreened: 1\n")

    def test_a_corrupt_state_file_does_not_stop_it(self):
        state = self.write("state.json", "{not json")
        out, err = io.StringIO(), io.StringIO()
        code = model_chain.main(
            ["--chains", self.chains, "--state", state, "catalogue",
             "--runs", self.runs, "--notes", self.notes],
            stdout=out, stderr=err, clock=lambda: NOW,
            environ={"DCFS_POOLS": self.pools},
            catalogue_runner=self.runner)
        self.assertEqual((code, out.getvalue(), err.getvalue()),
                         (0, "unscreened: 0\n", ""))

    def test_a_source_printing_invalid_utf8_is_read_not_fatal(self):
        code, text = model_chain.run_command([
            sys.executable, "-c",
            "import sys; sys.stdout.buffer.write(b'a\\xffb')"])
        self.assertEqual((code, text), (0, "a\ufffdb"))


class ShippedExclusionsTest(unittest.TestCase):
    def test_the_shipped_seed_lists_the_two_cloudflare_ids_with_reasons(self):
        excluded = model_chain.read_exclusions(
            [model_chain.config_seed(model_chain.EXCLUSIONS_NAME)])
        self.assertEqual(
            sorted(excluded),
            ["cloudflare-workers-ai/@cf/meta/llama-3.3-70b-instruct-fp8-fast",
             "cloudflare-workers-ai/@cf/qwen/qwen2.5-coder-32b-instruct"])
        self.assertTrue(all(reason.strip() for reason in excluded.values()))


if __name__ == "__main__":
    unittest.main()
