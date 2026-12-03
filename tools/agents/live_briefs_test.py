# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests live-brief selection with a real, isolated Git object database."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

import live_briefs


class LiveBriefsTest(unittest.TestCase):

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.repo = self.root / "repo"
        self.repo.mkdir()
        self.git("init", "-q", "-b", "main")
        self.git("config", "user.email", "fixture@example.invalid")
        self.git("config", "user.name", "Fixture")
        self.write("seed", "seed\n")
        self.git("add", ".")
        self.git("commit", "-qm", "seed")
        self.prompts = self.root / "prompts"
        self.prompts.mkdir()
        self.handoffs = self.root / "handoffs"
        self.handoffs.mkdir()
        self.write("docs/plan/efforts/README.md",
                   "| tooling | Hopper (was foreman-5) |\n")
        self.write("docs/plan/efforts/tooling/AGENTS.md", "F1 F2\n")
        # One file per row (F853).
        self.write("docs/plan/followups/F1.tsv",
                   "F1\t2026-11-11\tHopper (tooling)\tx\ty\topen: pending\n")
        self.write("docs/plan/followups/F2.tsv",
                   "F2\t2026-11-11\tHopper (tooling)\tx\ty\tdone: landed\n")
        (self.handoffs / "foreman-5.handoff.md").write_text(
            "F1.md F2.md branch.md old.md\n", encoding="utf-8")
        for name, text in {
                "F1.md": "Implement F1.\n",
                "F2.md": "Implement F2.\n",
                "F1-uncited.md": "Implement F1.\n",
                "branch.md": "Work on branch step-new.\n",
                "old.md": "Work on branch step-old.\n"}.items():
            (self.prompts / name).write_text(text, encoding="utf-8")
        self.git("branch", "step-old")
        self.git("checkout", "-qb", "step-new")
        self.write("new", "new\n")
        self.git("add", "new")
        self.git("commit", "-qm", "unlanded")
        self.git("checkout", "-q", "main")

    def git(self, *args):
        return subprocess.run(
            ["git", "-C", str(self.repo), *args], check=True,
            capture_output=True, text=True).stdout.strip()

    def write(self, name, text):
        path = self.repo / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")

    def test_open_job_or_unmerged_branch_but_never_uncited_history(self):
        before = self.git("status", "--porcelain")
        selected = live_briefs.collect(
            self.repo, self.prompts, self.handoffs, "main")
        self.assertEqual([p.name for p, _ in selected["tooling"][2]],
                         ["F1.md", "branch.md"])
        self.assertEqual(self.git("status", "--porcelain"), before)

    def test_copy_preserves_sources_and_redacts_sensitive_lines(self):
        source = self.prompts / "F1.md"
        text = ("Implement F1.\nAPI_TOKEN=not-a-real-credential\n"
                "Contact fixture@example.invalid\n"
                "Read /home/alice/private/file\n"
                "Read ~/.cache/dcfs/screen-keys/KEY.md\n")
        source.write_text(text, encoding="utf-8")
        selected = live_briefs.collect(
            self.repo, self.prompts, self.handoffs, "main")
        live_briefs.copy_selected(self.repo, selected)
        copied = (self.repo / "docs/plan/efforts/tooling/briefs/F1.md"
                  ).read_text(encoding="utf-8")
        self.assertNotIn("not-a-real-credential", copied)
        self.assertNotIn("fixture@", copied)
        self.assertNotIn("/home/alice", copied)
        self.assertNotIn("screen-keys/KEY", copied)
        self.assertEqual(source.read_text(encoding="utf-8"), text)
        self.assertFalse((self.repo / "docs/plan/efforts/tooling/handoff.md"
                          ).exists())

    def test_copy_keeps_commands_and_prose_verbatim(self):
        source = self.prompts / "F1.md"
        text = ("Run `python3 -I tools/agents/land.py --lane 3`\n"
                "I think our plan is mine, and a very long line follows "
                "that must not be wrapped because it holds a command: "
                "python3 -I tools/agents/foreman_session.py FILE MSG\n")
        source.write_text(text, encoding="utf-8")
        selected = live_briefs.collect(
            self.repo, self.prompts, self.handoffs, "main")
        live_briefs.copy_selected(self.repo, selected)
        copied = (self.repo / "docs/plan/efforts/tooling/briefs/F1.md"
                  ).read_text(encoding="utf-8")
        self.assertIn(text, copied)
        self.assertTrue(copied.rstrip().endswith("```"))

    def test_effort_without_foreman_mapping_is_skipped(self):
        other = self.repo / "docs/plan/efforts/other"
        other.mkdir()
        (other / "brief.md").write_text("its own brief\n", encoding="utf-8")
        selected = live_briefs.collect(
            self.repo, self.prompts, self.handoffs, "main")
        self.assertNotIn("other", selected)

    def test_no_live_job_has_placeholder_and_named_owner(self):
        for row in ("F1", "F2"):
            (self.repo / "docs/plan/followups" / (row + ".tsv")).unlink()
        self.git("branch", "-D", "step-new")
        selected = live_briefs.collect(
            self.repo, self.prompts, self.handoffs, "main")
        live_briefs.copy_selected(self.repo, selected)
        effort = self.repo / "docs/plan/efforts/tooling"
        self.assertTrue((effort / "briefs/.gitkeep").is_file())
        self.assertFalse((effort / "handoff.md").exists())

    def test_missing_followups_are_no_answer_not_no_open_rows(self):
        # docs/rules/process/fail-no-answer.md: no rows read is no answer.
        shutil.rmtree(self.repo / "docs/plan/followups")
        with self.assertRaises(FileNotFoundError):
            live_briefs.open_rows(self.repo)

    def test_a_malformed_followups_row_is_no_answer(self):
        self.write("docs/plan/followups/F3.tsv", "F3\tonly two\n")
        with self.assertRaisesRegex(ValueError, "F3.tsv"):
            live_briefs.open_rows(self.repo)

    def test_missing_handoff_is_not_an_empty_effort(self):
        (self.handoffs / "foreman-5.handoff.md").unlink()
        with self.assertRaises(FileNotFoundError):
            live_briefs.collect(self.repo, self.prompts, self.handoffs, "main")

    def test_aliases_need_an_open_owned_job_and_follow_prompt_citations(self):
        self.write("docs/plan/efforts/live-brief-jobs.tsv",
                   "effort\tbrief\tjob\n"
                   "tooling\tstanding.md\tF1\n"
                   "tooling\tclosed.md\tF2\n")
        (self.prompts / "standing.md").write_text("Follow F1.md\n")
        (self.prompts / "closed.md").write_text("Closed job\n")
        selected = live_briefs.collect(
            self.repo, self.prompts, self.handoffs, "main")
        self.assertEqual([p.name for p, _ in selected["tooling"][2]],
                         ["F1.md", "branch.md", "standing.md"])

    def test_copy_refuses_different_existing_file_before_writing(self):
        self.write("docs/plan/efforts/tooling/briefs/F1.md", "user work\n")
        selected = live_briefs.collect(
            self.repo, self.prompts, self.handoffs, "main")
        with self.assertRaisesRegex(ValueError, "different destination exists"):
            live_briefs.copy_selected(self.repo, selected)
        self.assertFalse((self.repo / "docs/plan/efforts/tooling/handoff.md"
                          ).exists())


if __name__ == "__main__":
    unittest.main()
