# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for citation_screen.py (plan step 25.106).

Network-free: the model calls are fakes, the sources are fixtures built in
a temporary directory.
"""

import gzip
import io
import json
import os
import subprocess
import tempfile
import unittest
import urllib.error
from unittest import mock

import citation_screen

KERNEL_COMMENT = """\
int before;
// The target of the symlink (readlink_copy, fs/namei.c:6402, Linux
// v7.3-rc7). Procfs links report size 0 (fs/proc/self.c:36-53 and
// fs/proc/base.c:2660 set no i_size).
int after;
"""


def write(root, rel, text):
    path = os.path.join(root, rel)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)
    return path


def numbered(first, count):
    return "".join("line %d\n" % n for n in range(first, first + count))


class CommentBlocksTest(unittest.TestCase):

    def test_slash_slash_block_is_joined_and_stripped(self):
        blocks = citation_screen.comment_blocks(
            "a.cc", "int x;\n// one two\n// three\nint y;\n  // four\n")
        self.assertEqual(blocks, [(2, "one two three"), (5, "four")])

    def test_hash_block_in_python_and_shell(self):
        blocks = citation_screen.comment_blocks(
            "a.py", "x = 1  # not a block start\n# one\n#   two\n")
        self.assertEqual(blocks, [(2, "one two")])

    def test_markdown_is_not_scanned(self):
        self.assertEqual(
            citation_screen.comment_blocks("a.md", "// not a comment\n"), [])


class FindCitationsTest(unittest.TestCase):

    def test_kernel_citation_wrapped_over_comment_lines(self):
        cites, skipped = citation_screen.find_citations(
            "dcfs/a.cc", KERNEL_COMMENT)
        first = cites[0]
        self.assertEqual(
            (first.kind, first.source, first.version, first.first,
             first.last, first.origin),
            ("kernel", "fs/namei.c", "v7.3-rc7", 6402, 6402, "dcfs/a.cc:2"))
        self.assertEqual(
            first.claim,
            "The target of the symlink (readlink_copy, fs/namei.c:6402, "
            "Linux v7.3-rc7).")
        self.assertEqual(dict(skipped), {})

    def test_every_citation_of_a_block_is_its_own_pair(self):
        cites, _ = citation_screen.find_citations("dcfs/a.cc", KERNEL_COMMENT)
        self.assertEqual(
            [(c.source, c.first, c.last) for c in cites],
            [("fs/namei.c", 6402, 6402), ("fs/proc/self.c", 36, 53),
             ("fs/proc/base.c", 2660, 2660)])
        # The second and third share one sentence, which is their claim, and
        # the previous sentence is added for context.
        self.assertIn("Procfs links report size 0", cites[1].claim)
        self.assertEqual(cites[1].claim, cites[2].claim)
        self.assertIn("The target of the symlink", cites[1].claim)

    def test_a_version_may_end_a_sentence(self):
        # `(All Linux v7.3-rc7.)` once matched as v7.3 and then as nothing.
        for text, version in (
                ("// Stat (fs/a.c:10, All Linux v7.3-rc7.)\n", "v7.3-rc7"),
                ("// Stat (fs/a.c:10, Linux v7.3.)\n", "v7.3"),
                ("// Stat (fs/a.c:10, Linux v7.3.1.)\n", "v7.3.1"),
                ("// Stat (fs/a.c:10, Linux v6.12.1.)\n", "v6.12.1")):
            cites, skipped = citation_screen.find_citations("dcfs/a.cc", text)
            self.assertEqual([c.version for c in cites], [version], text)
            self.assertEqual(dict(skipped), {}, text)

    def test_a_version_followed_by_more_version_is_not_one(self):
        cites, skipped = citation_screen.find_citations(
            "dcfs/a.cc", "// Stat (fs/a.c:10, Linux v7.3-rc7x).\n")
        self.assertEqual(cites, [])
        self.assertEqual(sum(skipped.values()), 1)

    def test_each_citation_takes_the_nearest_version(self):
        text = ("// Old (fs/a.c:10, Linux v7.3-rc4); new (fs/b.c:20, Linux\n"
                "// v7.3-rc7).\n")
        cites, _ = citation_screen.find_citations("dcfs/a.cc", text)
        self.assertEqual([c.version for c in cites],
                         ["v7.3-rc4", "v7.3-rc7"])

    def test_kernel_path_without_a_version_is_counted_not_paired(self):
        cites, skipped = citation_screen.find_citations(
            "dcfs/a.cc", "// See fs/namei.c:6402 for the cap.\n")
        self.assertEqual(cites, [])
        self.assertEqual(dict(skipped), {"unpinned kernel citation": 1})

    def test_repository_citation(self):
        cites, _ = citation_screen.find_citations(
            "docs/x.sh", "# The gate is tools/coverage_gate.sh:93-95 here.\n")
        self.assertEqual(
            [(c.kind, c.source, c.version, c.first, c.last) for c in cites],
            [("repo", "tools/coverage_gate.sh", None, 93, 95)])

    def test_man_page_section_citation(self):
        text = ("// Reads the link as readlink(2) NOTES says, and\n"
                '// signal(7), section "Signal mask" too.\n')
        cites, _ = citation_screen.find_citations("dcfs/a.cc", text)
        self.assertEqual(
            [(c.kind, c.source, c.heading) for c in cites],
            [("man", "readlink(2)", "NOTES"),
             ("man", "signal(7)", "Signal mask")])

    def test_man_page_without_a_section_is_not_a_citation(self):
        cites, skipped = citation_screen.find_citations(
            "dcfs/a.cc", "// As open(2) does, it fails.\n")
        self.assertEqual((cites, dict(skipped)), ([], {}))

    def test_citation_outside_comments_is_ignored(self):
        cites, _ = citation_screen.find_citations(
            "dcfs/a.cc", 'const char *s = "fs/namei.c:6402 v7.3-rc7";\n')
        self.assertEqual(cites, [])


class SourcesTest(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.kernel = os.path.join(self.dir.name, "linux")
        self.repo = os.path.join(self.dir.name, "repo")
        self.man = os.path.join(self.dir.name, "man")
        write(self.kernel, "fs/namei.c", numbered(1, 100))
        write(self.repo, "dcfs/a.cc", numbered(1, 20))

    def sources(self):
        return citation_screen.Sources(
            kernel_tree=self.kernel, kernel_version="v7.3-rc7",
            repo_root=self.repo, man_dir=self.man)

    def cite(self, **kw):
        fields = dict(kind="kernel", source="fs/namei.c", version="v7.3-rc7",
                      first=50, last=50, heading=None, claim="c",
                      origin="dcfs/a.cc:1")
        fields.update(kw)
        return citation_screen.Citation(**fields)

    def test_kernel_window_is_numbered_around_the_cited_line(self):
        text, why = self.sources().fetch(self.cite())
        self.assertIsNone(why)
        lines = text.split("\n")
        self.assertEqual(lines[0], "%d| line %d" % (
            50 - citation_screen.WINDOW_BEFORE,
            50 - citation_screen.WINDOW_BEFORE))
        self.assertEqual(lines[-1], "%d| line %d" % (
            50 + citation_screen.WINDOW_AFTER,
            50 + citation_screen.WINDOW_AFTER))

    def test_range_window_is_capped(self):
        text, _ = self.sources().fetch(self.cite(first=10, last=90))
        self.assertEqual(len(text.split("\n")), citation_screen.MAX_LINES)

    def test_window_stops_at_the_file_start_and_end(self):
        text, _ = self.sources().fetch(self.cite(first=1, last=1))
        self.assertTrue(text.startswith("1| line 1\n"))
        text, _ = self.sources().fetch(self.cite(first=100, last=100))
        self.assertTrue(text.endswith("100| line 100"))

    def test_unfetchable_kernel_citations_say_why(self):
        sources = self.sources()
        self.assertEqual(
            sources.fetch(self.cite(source="fs/none.c"))[1],
            "file not in the kernel tree")
        self.assertEqual(
            sources.fetch(self.cite(first=500, last=500))[1],
            "line beyond the end of the file")
        self.assertEqual(
            sources.fetch(self.cite(version="v7.3-rc4"))[1],
            "kernel version not available")

    def test_no_kernel_tree_skips_kernel_citations(self):
        sources = citation_screen.Sources(
            kernel_tree=None, kernel_version=None, repo_root=self.repo,
            man_dir=self.man)
        self.assertEqual(sources.fetch(self.cite())[1],
                         "no kernel tree given")

    def test_git_tree_serves_any_tag(self):
        git = ["git", "-C", self.kernel, "-c", "user.name=t",
               "-c", "user.email=t@example.com"]
        subprocess.run(git + ["init", "-q"], check=True)
        subprocess.run(git + ["add", "."], check=True)
        subprocess.run(git + ["commit", "-q", "-m", "x"], check=True)
        subprocess.run(git + ["tag", "v7.3-rc4"], check=True)
        write(self.kernel, "fs/namei.c", "changed\n" + numbered(1, 100))
        text, why = self.sources().fetch(self.cite(version="v7.3-rc4"))
        self.assertIsNone(why)
        self.assertIn("50| line 50", text)

    def test_repository_citation_reads_the_checkout(self):
        text, why = self.sources().fetch(
            self.cite(kind="repo", source="dcfs/a.cc", version=None,
                      first=5, last=6))
        self.assertIsNone(why)
        self.assertIn("5| line 5\n6| line 6", text)
        self.assertEqual(
            self.sources().fetch(self.cite(
                kind="repo", source="dcfs/none.cc", version=None))[1],
            "file not in the repository")

    def test_man_section_is_cleaned_roff(self):
        page = (".TH READLINK 2\n.SH NAME\nreadlink \\- read\n"
                ".SH NOTES\n.PP\nA \\fBbold\\fR word.\n.IP \\(bu\nitem\n"
                ".SH BUGS\nnone\n")
        os.makedirs(os.path.join(self.man, "man2"))
        with gzip.open(os.path.join(self.man, "man2", "readlink.2.gz"),
                       "wt", encoding="utf-8") as f:
            f.write(page)
        cite = self.cite(kind="man", source="readlink(2)", version=None,
                         first=None, last=None, heading="NOTES")
        text, why = self.sources().fetch(cite)
        self.assertIsNone(why)
        self.assertEqual(text, "A bold word.\nitem")
        self.assertEqual(
            self.sources().fetch(self.cite(
                kind="man", source="readlink(2)", heading="CAVEATS",
                version=None, first=None, last=None))[1],
            "man page section not found")
        self.assertEqual(
            self.sources().fetch(self.cite(
                kind="man", source="nosuch(2)", heading="NOTES",
                version=None, first=None, last=None))[1],
            "man page not installed")


class PromptAndVerdictTest(unittest.TestCase):

    def pair(self):
        return citation_screen.Pair(
            origin="dcfs/a.cc:2", kind="kernel", source="fs/namei.c",
            version="v7.3-rc7", first=50, last=50, heading=None,
            claim="readlink_copy caps nothing.", lines="50| x = 1;")

    def test_prompt_is_closed_and_carries_claim_and_lines(self):
        prompt = citation_screen.screen_prompt(self.pair())
        self.assertIn("readlink_copy caps nothing.", prompt)
        self.assertIn("50| x = 1;", prompt)
        self.assertIn("fs/namei.c:50", prompt)
        self.assertIn("v7.3-rc7", prompt)
        self.assertIn("supports", prompt)
        self.assertIn("does not", prompt)
        self.assertIn("cannot tell", prompt)

    def test_screen_prompt_turns_qwens_thinking_off(self):
        # Qwen's soft switch; what it changed is in the measurement note,
        # docs/plan/notes/citation-screen-2026-10-24.md.
        self.assertTrue(citation_screen.screen_prompt(
            self.pair()).rstrip().endswith("/no_think"))

    def test_strict_parse_of_a_good_answer(self):
        self.assertEqual(
            citation_screen.parse_verdict("supports\nThe line caps nothing."),
            ("supports", "The line caps nothing."))
        self.assertEqual(
            citation_screen.parse_verdict("Does not\n\nit caps at buflen\n"),
            ("does not", "it caps at buflen"))
        self.assertEqual(
            citation_screen.parse_verdict("cannot tell\nno body shown")[0],
            "cannot tell")

    def test_anything_else_is_cannot_tell(self):
        for bad in ("", "supports", "supports.\nreason", "Verdict: supports\nx",
                    "supports\nreason\nmore", "maybe\nreason", "yes\nx",
                    "supports\n  \n"):
            with self.subTest(bad=bad):
                verdict, reason = citation_screen.parse_verdict(bad)
                self.assertEqual(verdict, "cannot tell")
                self.assertIn("unparsed", reason)

    def test_escalation_prompt_names_the_first_answer(self):
        prompt = citation_screen.confirm_prompt(
            self.pair(), "does not", "it caps at buflen")
        self.assertIn("readlink_copy caps nothing.", prompt)
        self.assertIn("50| x = 1;", prompt)
        self.assertIn("does not", prompt)
        self.assertIn("it caps at buflen", prompt)
        self.assertIn("confirmed", prompt)
        self.assertIn("rejected", prompt)

    def test_confirmation_parse_is_strict(self):
        self.assertEqual(
            citation_screen.parse_confirmation("confirmed\nline 50 caps"),
            ("confirmed", "line 50 caps"))
        self.assertEqual(
            citation_screen.parse_confirmation("Rejected\nit is fine"),
            ("rejected", "it is fine"))
        self.assertEqual(
            citation_screen.parse_confirmation("confirmed!\nx")[0], "unclear")
        self.assertEqual(citation_screen.parse_confirmation("")[0], "unclear")


class OpencodeTest(unittest.TestCase):

    def run_with(self, stdout, returncode=0):
        completed = subprocess.CompletedProcess([], returncode, stdout, "e")
        with mock.patch.object(subprocess, "run",
                               return_value=completed) as run:
            result = citation_screen.opencode_ask("totoro/qwen3.5-9b", "Q?")
        return result, run

    def test_command_is_closed_book_from_the_cli_directory(self):
        events = json.dumps({"type": "text", "part": {"text": "supports"}})
        result, run = self.run_with(events + "\n")
        self.assertEqual(result, "supports")
        args, kwargs = run.call_args
        self.assertEqual(
            args[0],
            ["opencode", "run", "--format", "json", "--agent", "closed-book",
             "-m", "totoro/qwen3.5-9b", "Q?"])
        self.assertEqual(kwargs["cwd"], "/tmp/opencode/cli")
        # opencode finds its project by $PWD, which a child's cwd leaves as
        # the caller's: without this it does not find the closed-book agent.
        self.assertEqual(kwargs["env"]["PWD"], "/tmp/opencode/cli")
        self.assertEqual(kwargs["timeout"], 600)

    def test_text_parts_are_joined_and_other_events_ignored(self):
        lines = [
            {"type": "reasoning", "part": {"text": "thinking"}},
            {"type": "text", "part": {"text": "does not\n"}},
            {"type": "text", "part": {"text": "reason"}},
            {"type": "step_finish", "part": {}},
        ]
        result, _ = self.run_with(
            "\n".join(json.dumps(x) for x in lines) + "\nnot json\n")
        self.assertEqual(result, "does not\nreason")

    def test_failure_and_timeout_are_model_errors(self):
        with self.assertRaises(citation_screen.ModelError):
            self.run_with("", returncode=1)
        error = json.dumps({"type": "error", "error": {
            "message": 'Agent not found: "closed-book"'}})
        with self.assertRaisesRegex(citation_screen.ModelError,
                                    "Agent not found"):
            self.run_with(error + "\n", returncode=1)
        with mock.patch.object(
                subprocess, "run",
                side_effect=subprocess.TimeoutExpired("opencode", 600)):
            with self.assertRaisesRegex(citation_screen.ModelError,
                                        "timeout"):
                citation_screen.opencode_ask("m", "Q?")


class TimeoutTest(unittest.TestCase):
    """A call that times out must not leave its request on the server.

    `opencode run` is a client of a background service; killing it leaves the
    session generating, and totoro has one slot: the next call queues behind
    a runaway answer (seen 2026-10-24, 40 minutes).
    """

    def expire(self, partial):
        error = subprocess.TimeoutExpired("opencode", 600, output=partial)
        done = subprocess.CompletedProcess([], 0, '{"interrupted":true}', "")
        with mock.patch.object(subprocess, "run",
                               side_effect=[error, done]) as run:
            with self.assertRaisesRegex(citation_screen.ModelError,
                                        "timeout"):
                citation_screen.opencode_ask("totoro/qwen3.5-9b", "Q?")
        return run

    def test_the_session_is_interrupted(self):
        started = json.dumps({"type": "step_start",
                              "sessionID": "ses_abc123"}) + "\n"
        for partial in (started, started.encode()):
            with self.subTest(partial=type(partial).__name__):
                run = self.expire(partial)
                self.assertEqual(run.call_count, 2)
                args, kwargs = run.call_args
                self.assertEqual(
                    args[0], ["opencode", "api", "post",
                              "/api/session/ses_abc123/interrupt"])
                self.assertEqual(kwargs["cwd"], "/tmp/opencode/cli")

    def test_a_timeout_before_any_event_has_no_session_to_interrupt(self):
        error = subprocess.TimeoutExpired("opencode", 600, output=None)
        with mock.patch.object(subprocess, "run",
                               side_effect=[error]) as run:
            with self.assertRaises(citation_screen.ModelError):
                citation_screen.opencode_ask("m", "Q?")
        self.assertEqual(run.call_count, 1)


class HttpAskTest(unittest.TestCase):
    """Totoro called as llama.cpp's OpenAI endpoint, not through opencode.

    Through opencode a prompt can run away: the request sets no token limit,
    and the server keeps generating after the client interrupts (a 28,000
    token answer to a two-line question, 2026-10-24), on a server with one
    slot. Here the request carries a limit and turns thinking off.
    """

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        write(self.dir.name, "key", "SECRET\n")
        self.config = write(self.dir.name, "opencode.json", json.dumps({
            "provider": {"totoro": {"options": {
                "baseURL": "http://t.example:8080/v1",
                "apiKey": "{file:%s/key}" % self.dir.name}}}}))

    def response(self, body):
        reply = mock.MagicMock()
        reply.__enter__.return_value.read.return_value = json.dumps(
            body).encode()
        return reply

    def ask(self, urlopen):
        with mock.patch("urllib.request.urlopen", urlopen):
            return citation_screen.http_ask(
                "totoro/qwen3.5-9b", "Q?", config_path=self.config)

    def test_request_has_a_limit_and_no_thinking(self):
        urlopen = mock.Mock(return_value=self.response({"choices": [{
            "message": {"content": "supports\nfine\n"},
            "finish_reason": "stop"}]}))
        self.assertEqual(self.ask(urlopen), "supports\nfine\n")
        request = urlopen.call_args[0][0]
        self.assertEqual(request.full_url,
                         "http://t.example:8080/v1/chat/completions")
        self.assertEqual(request.get_header("Authorization"),
                         "Bearer SECRET")
        body = json.loads(request.data)
        self.assertEqual(body["messages"],
                         [{"role": "user", "content": "Q?"}])
        self.assertEqual(body["max_tokens"], citation_screen.MAX_ANSWER_TOKENS)
        self.assertEqual(body["chat_template_kwargs"],
                         {"enable_thinking": False})
        self.assertEqual(urlopen.call_args[1]["timeout"], 600)

    def test_failures_are_model_errors(self):
        for failure, text in (
                (urllib.error.URLError("refused"), "refused"),
                (TimeoutError("timed out"), "timeout"),
                (ValueError("bad json"), "bad json")):
            with self.subTest(text=text):
                with self.assertRaisesRegex(citation_screen.ModelError, text):
                    self.ask(mock.Mock(side_effect=failure))

    def test_an_answer_cut_at_the_limit_is_a_model_error(self):
        urlopen = mock.Mock(return_value=self.response({"choices": [{
            "message": {"content": "supports\nbecause the"},
            "finish_reason": "length"}]}))
        with self.assertRaisesRegex(citation_screen.ModelError, "cut off"):
            self.ask(urlopen)

    def test_transport_http_sends_only_totoro_there(self):
        with mock.patch.object(citation_screen, "http_ask",
                               return_value="h") as http, \
                mock.patch.object(citation_screen, "opencode_ask",
                                  return_value="o") as opencode:
            ask = citation_screen.make_ask("http")
            self.assertEqual(ask("totoro/qwen3.5-9b", "Q"), "h")
            self.assertEqual(ask("opencode-go/x", "Q"), "o")
            self.assertEqual(citation_screen.make_ask("opencode")(
                "totoro/qwen3.5-9b", "Q"), "o")
        http.assert_called_once_with("totoro/qwen3.5-9b", "Q")
        self.assertEqual(opencode.call_count, 2)


class ScreenTest(unittest.TestCase):

    def pairs(self):
        return [
            citation_screen.Pair(
                origin="dcfs/a.cc:%d" % n, kind="kernel", source="fs/a.c",
                version="v7.3-rc7", first=n, last=n, heading=None,
                claim="claim %d" % n, lines="%d| code" % n)
            for n in (1, 2, 3, 4)]

    def test_only_non_supports_answers_are_escalated(self):
        answers = {
            "claim 1": "supports\nfine",
            "claim 2": "does not\nwrong line",
            "claim 3": "cannot tell\nno body",
            "claim 4": "garbage",
        }
        asked = []

        def ask(model, prompt):
            asked.append(model)
            if model == "screen/model":
                return next(v for k, v in answers.items() if k in prompt)
            return "confirmed\nreally wrong"

        results = citation_screen.screen(
            self.pairs(), ask, "screen/model", "chain/model")
        self.assertEqual(
            [(r["origin"], r["screen"], r["confirm"]) for r in results],
            [("dcfs/a.cc:1", "supports", None),
             ("dcfs/a.cc:2", "does not", "confirmed"),
             ("dcfs/a.cc:3", "cannot tell", "confirmed"),
             ("dcfs/a.cc:4", "cannot tell", "confirmed")])
        self.assertEqual(asked.count("chain/model"), 3)
        self.assertEqual(asked.count("screen/model"), 4)

    def test_rejection_and_model_errors_are_recorded(self):
        def ask(model, prompt):
            if model == "screen/model":
                if "claim 1" in prompt:
                    raise citation_screen.ModelError("timeout after 600 s")
                return "does not\nwrong"
            if "claim 2" in prompt:
                return "rejected\nit is fine"
            raise citation_screen.ModelError("provider down")

        results = citation_screen.screen(
            self.pairs()[:3], ask, "screen/model", "chain/model")
        self.assertEqual(results[0]["screen"], "cannot tell")
        self.assertIn("timeout", results[0]["screen_reason"])
        self.assertEqual(results[0]["confirm"], "unavailable")
        self.assertEqual(results[1]["confirm"], "rejected")
        self.assertEqual(results[2]["confirm"], "unavailable")

    def test_no_escalation_model_leaves_confirmation_unavailable(self):
        results = citation_screen.screen(
            self.pairs()[:1], lambda m, p: "does not\nwrong",
            "screen/model", None)
        self.assertEqual(results[0]["confirm"], "unavailable")


class ScoreTest(unittest.TestCase):

    def result(self, label, screen, confirm=None):
        return {"label": label, "screen": screen, "confirm": confirm}

    def test_counts_hits_misses_and_false_alarms(self):
        results = [
            self.result("wrong", "does not", "confirmed"),      # hit, kept
            self.result("wrong", "cannot tell", "rejected"),    # hit, lost
            self.result("wrong", "supports"),                   # miss
            self.result("right", "supports"),                   # quiet
            self.result("right", "does not", "confirmed"),      # false alarm
            self.result("right", "cannot tell", "rejected"),    # cleared
        ]
        self.assertEqual(
            citation_screen.score(results),
            {"wrong": 3, "right": 3,
             "screen": {"hits": 2, "misses": 1, "false_alarms": 2},
             "confirmed": {"hits": 1, "misses": 2, "false_alarms": 1}})


class MainTest(unittest.TestCase):

    def test_pairs_lists_pairs_and_counts_what_it_skipped(self):
        with tempfile.TemporaryDirectory() as root:
            kernel = os.path.join(root, "linux")
            write(kernel, "fs/namei.c", numbered(1, 8000))
            write(root, "repo/dcfs/a.cc",
                  KERNEL_COMMENT + "// Also fs/none.c:3 (Linux v7.3-rc7).\n"
                  "int z;\n// And fs/open.c:4.\n")
            out = os.path.join(root, "pairs.jsonl")
            stderr = io.StringIO()
            with mock.patch("sys.stderr", stderr):
                status = citation_screen.main([
                    "pairs", "--repo", os.path.join(root, "repo"),
                    "--kernel-tree", kernel, "--kernel-version", "v7.3-rc7",
                    "--output", out, "dcfs/a.cc"])
            report = stderr.getvalue()
            with open(out, encoding="utf-8") as f:
                rows = [json.loads(line) for line in f]
        self.assertEqual(status, 0)
        self.assertEqual([r["source"] for r in rows], ["fs/namei.c"])
        self.assertIn("1 pairs", report)
        self.assertIn("4 skipped", report)
        self.assertIn("unpinned kernel citation: 1", report)
        self.assertIn("file not in the kernel tree: 3", report)

    def test_score_reads_results_and_prints_the_counts(self):
        with tempfile.TemporaryDirectory() as root:
            path = write(root, "r.jsonl", json.dumps(
                {"label": "wrong", "screen": "does not",
                 "confirm": "confirmed"}) + "\n")
            stdout = io.StringIO()
            with mock.patch("sys.stdout", stdout):
                status = citation_screen.main(["score", path])
            printed = json.loads(stdout.getvalue())
        self.assertEqual(status, 0)
        self.assertEqual(printed["screen"]["hits"], 1)


class SeedTest(unittest.TestCase):

    def row(self, claim, first=10, last=12):
        return {"kind": "kernel", "source": "fs/namei.c",
                "version": "v7.3-rc7", "first": first, "last": last,
                "heading": None, "claim": claim, "origin": "a.cc:1",
                "label": "right", "label_source": "read by hand"}

    def test_line_shift_moves_the_cited_range_and_labels_it_wrong(self):
        shifted = citation_screen.seed_line_shift(self.row("c"), 137)
        self.assertEqual((shifted["first"], shifted["last"]), (147, 149))
        self.assertEqual(shifted["label"], "wrong")
        self.assertEqual(shifted["label_source"],
                         "seeded: lines shifted by 137")
        self.assertEqual(shifted["claim"], "c")

    def test_command_shifts_up_where_down_would_pass_the_range_start(self):
        # Moves a line by the offset, up when the line is past the offset so
        # the new line stays in the file.
        self.assertEqual(citation_screen.shift_for(300, 137), -137)
        self.assertEqual(citation_screen.shift_for(10, 137), 137)

    def test_claim_swap_rotates_the_claims_among_the_rows(self):
        rows = [self.row("one", 1, 1), self.row("two", 2, 2),
                self.row("three", 3, 3)]
        swapped = citation_screen.seed_claim_swap(rows)
        self.assertEqual([(r["first"], r["claim"]) for r in swapped],
                         [(1, "two"), (2, "three"), (3, "one")])
        self.assertEqual({r["label"] for r in swapped}, {"wrong"})
        self.assertEqual(swapped[0]["label_source"],
                         "seeded: claim of a.cc:1 on another citation")

    def test_seed_command_writes_shifts_then_swaps(self):
        with tempfile.TemporaryDirectory() as root:
            kernel = os.path.join(root, "linux")
            write(kernel, "fs/namei.c", numbered(1, 400))
            rows = [self.row("c%d" % n, first, first)
                    for n, first in ((1, 300), (2, 20), (3, 30))]
            labels = write(root, "labels.jsonl",
                           "".join(json.dumps(r) + "\n" for r in rows))
            out = os.path.join(root, "seeded.jsonl")
            status = citation_screen.main([
                "seed", labels, "--shift", "1", "--swap", "2", "--output",
                out])
            with open(out, encoding="utf-8") as f:
                seeded = [json.loads(line) for line in f]
        self.assertEqual(status, 0)
        self.assertEqual([(r["first"], r["claim"]) for r in seeded],
                         [(163, "c1"), (20, "c3"), (30, "c2")])


class ResumeTest(unittest.TestCase):

    def test_resume_skips_the_pairs_already_in_the_output(self):
        with tempfile.TemporaryDirectory() as root:
            kernel = os.path.join(root, "linux")
            write(kernel, "fs/namei.c", numbered(1, 100))
            rows = [{"kind": "kernel", "source": "fs/namei.c",
                     "version": "v7.3-rc7", "first": n, "last": n,
                     "heading": None, "claim": "claim %d" % n,
                     "origin": "a.cc:%d" % n, "label": "right"}
                    for n in (10, 20)]
            labels = write(root, "labels.jsonl",
                           "".join(json.dumps(r) + "\n" for r in rows))
            out = os.path.join(root, "out.jsonl")
            arguments = ["screen", "--kernel-tree", kernel,
                         "--kernel-version", "v7.3-rc7", "--labels", labels,
                         "--model", "screen/model", "--confirm-model",
                         "chain/model", "--transport", "opencode",
                         "--output", out]
            asked = []

            def ask(model, prompt):
                asked.append(prompt)
                return "supports\nfine"

            with mock.patch.object(citation_screen, "opencode_ask", ask):
                citation_screen.main(arguments)
                self.assertEqual(len(asked), 2)
                # A second run without --resume starts the file again.
                citation_screen.main(arguments)
                self.assertEqual(len(asked), 4)
                # With --resume nothing is asked for what is in the file.
                citation_screen.main(arguments + ["--resume"])
                self.assertEqual(len(asked), 4)
                # Drop the last result, as a killed run would leave it.
                with open(out, encoding="utf-8") as f:
                    first = f.readline()
                with open(out, "w", encoding="utf-8") as f:
                    f.write(first)
                citation_screen.main(arguments + ["--resume"])
                self.assertEqual(len(asked), 5)
                self.assertIn("claim 20", asked[-1])
            with open(out, encoding="utf-8") as f:
                self.assertEqual(
                    [json.loads(line)["origin"] for line in f],
                    ["a.cc:10", "a.cc:20"])


class DefaultPipelineTest(unittest.TestCase):
    """The default is the stronger model alone, then its own confirmation.

    The orchestrator's ruling of 2026-10-24 from the measured table
    (docs/plan/notes/citation-screen-2026-10-24.md): totoro as the first
    screen hid a wrong citation and spared the stronger model 6 of 38 pairs.
    """

    def run_screen(self, extra, chain="chain/model"):
        with tempfile.TemporaryDirectory() as root:
            kernel = os.path.join(root, "linux")
            write(kernel, "fs/namei.c", numbered(1, 100))
            row = {"kind": "kernel", "source": "fs/namei.c",
                   "version": "v7.3-rc7", "first": 10, "last": 10,
                   "heading": None, "claim": "claim 10",
                   "origin": "a.cc:10", "label": "right"}
            labels = write(root, "labels.jsonl", json.dumps(row) + "\n")
            out = os.path.join(root, "out.jsonl")
            calls = []

            def ask(model, prompt):
                calls.append(("opencode", model))
                return "does not\nwrong" if len(calls) == 1 else (
                    "confirmed\nreally")

            def http(model, prompt):
                calls.append(("http", model))
                return "does not\nwrong"

            with mock.patch.object(citation_screen, "opencode_ask", ask), \
                    mock.patch.object(citation_screen, "http_ask", http), \
                    mock.patch.object(citation_screen, "chain_model",
                                      lambda: chain):
                status = citation_screen.main([
                    "screen", "--kernel-tree", kernel, "--kernel-version",
                    "v7.3-rc7", "--labels", labels, "--output", out] + extra)
            results = []
            if os.path.exists(out):
                with open(out, encoding="utf-8") as f:
                    results = [json.loads(line) for line in f]
        return status, calls, results

    def test_default_asks_the_chain_model_to_screen_and_to_confirm(self):
        status, calls, results = self.run_screen([])
        self.assertEqual(status, 0)
        self.assertEqual(calls, [("opencode", "chain/model"),
                                 ("opencode", "chain/model")])
        self.assertEqual(results[0]["confirm"], "confirmed")

    def test_totoro_screens_first_only_when_asked_for(self):
        status, calls, results = self.run_screen(
            ["--model", "totoro/qwen3.5-9b"])
        self.assertEqual(status, 0)
        self.assertEqual(calls, [("http", "totoro/qwen3.5-9b"),
                                 ("opencode", "chain/model")])

    def test_no_chain_model_and_no_model_is_an_error(self):
        status, calls, results = self.run_screen([], chain=None)
        self.assertNotEqual(status, 0)
        self.assertEqual(calls, [])


class RepoCitationsTest(unittest.TestCase):
    """The repository citations of free text, which research_check.py reads
    from a note with the parsing find_citations uses."""

    def test_it_lists_repository_citations_with_their_offsets(self):
        text = "See tools/a.py:3-5, fs/fuse/file.c:9 (v7.3) and docs/p.md:7."
        self.assertEqual(
            [("tools/a.py", 3, 5, 4), ("docs/p.md", 7, 7, 48)],
            citation_screen.repo_citations(text))

    def test_it_finds_none_in_text_without_a_path_and_line(self):
        self.assertEqual(
            [], citation_screen.repo_citations("tools/a.py and a.py:3"))


if __name__ == "__main__":
    unittest.main()
