# SPDX-License-Identifier: MIT
"""Self-check of the pinned-guide reader and the section extractor
(tools/pinned_guides.py, tools/google_section.py).

A fixture directory stands in for the pinned google/styleguide archive: a
small cppguide.html, pyguide.md and shellguide.md with the same anchor forms
as the real ones.
"""

import contextlib
import io
import os
import sys
import tempfile
import unittest

import google_section
import pinned_guides
from pinned_guides_fixture import pinned_fixture


class PinnedTest(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.pinned = self.dir.name
        pinned_fixture(self.pinned)

    def tearDown(self):
        self.dir.cleanup()

    def anchors(self, guide):
        return [s.anchor for s in pinned_guides.sections(self.pinned, guide)]


class SectionsTest(PinnedTest):

    def test_cpp_sections_are_the_h2_and_h3_ids_in_document_order(self):
        self.assertEqual(
            ["Background", "Self_contained_Headers", "Naming"],
            self.anchors("cpp"))

    def test_a_cpp_title_has_no_tags_or_entities(self):
        titles = [s.title for s in pinned_guides.sections(self.pinned, "cpp")]
        self.assertEqual(
            ["Background", "Self-contained & Headers", "Naming"], titles)

    def test_a_cpp_alias_id_is_not_a_section(self):
        self.assertNotIn("The_-inl.h_Files", self.anchors("cpp"))

    def test_python_sections_use_the_first_anchor_before_the_heading(self):
        self.assertEqual(["s2-lang", "s2.1-lint", "s2.2-imports"],
                         self.anchors("python"))

    def test_python_definition_and_decision_headings_are_not_sections(self):
        self.assertNotIn("s2.1.1-definition", self.anchors("python"))
        self.assertNotIn("s2.1.4-decision", self.anchors("python"))

    def test_a_hash_line_in_a_code_fence_is_not_a_heading(self):
        titles = [s.title for s in pinned_guides.sections(
            self.pinned, "python")]
        self.assertNotIn("not a heading", titles)

    def test_shell_sections_are_the_anchored_headings(self):
        self.assertEqual(["s1-background", "s1.1-which-shell"],
                         self.anchors("shell"))

    def test_section_order_and_levels_follow_the_document(self):
        found = pinned_guides.sections(self.pinned, "python")
        self.assertEqual([2, 3, 3], [s.level for s in found])
        self.assertEqual("2.1 Lint", found[1].title)

    def test_an_unknown_guide_is_an_error(self):
        with self.assertRaises(KeyError):
            pinned_guides.sections(self.pinned, "cobol")


class SectionTextTest(PinnedTest):

    def text(self, guide, anchor, convert=None):
        return pinned_guides.section_text(
            self.pinned, guide, anchor, convert or (lambda html: html))

    def test_a_markdown_section_runs_to_the_next_heading_of_its_level(self):
        text = self.text("python", "s2.1-lint")
        self.assertTrue(text.startswith("### 2.1 Lint\n"), text)
        self.assertIn("Run pylint.", text)
        self.assertIn("Decision text", text)
        self.assertIn("# not a heading", text)
        self.assertNotIn("2.2 Imports", text)

    def test_the_anchors_of_the_next_section_are_not_in_the_text(self):
        self.assertNotIn("s2.2-imports", self.text("python", "s2.1-lint"))

    def test_the_last_section_runs_to_the_end(self):
        self.assertTrue(
            self.text("python", "s2.2-imports").endswith("Imports text.\n"))

    def test_a_cpp_section_is_converted_from_its_html(self):
        seen = []
        out = self.text("cpp", "Self_contained_Headers",
                        lambda html: seen.append(html) or "MARKDOWN")
        self.assertEqual("MARKDOWN", out)
        self.assertIn("All header files should be self-contained.", seen[0])
        self.assertIn("Decision text.", seen[0])
        self.assertNotIn("Naming text.", seen[0])
        self.assertNotIn("Intro text.", seen[0])

    def test_an_unknown_anchor_is_an_error(self):
        with self.assertRaises(KeyError):
            self.text("cpp", "No_Such_Section")


class FindPinnedTest(unittest.TestCase):

    def test_the_fetched_archive_is_found_through_the_bazel_symlink(self):
        with tempfile.TemporaryDirectory() as root:
            out = os.path.join(root, "output_base")
            archive = os.path.join(
                out, "external", "+http_archive+google_styleguide")
            os.makedirs(archive)
            os.makedirs(os.path.join(out, "execroot", "_main", "external"))
            os.symlink(os.path.join(out, "execroot", "_main"),
                       os.path.join(root, "bazel-w"))
            self.assertEqual(archive, pinned_guides.find_pinned(root))

    def test_a_symlink_that_is_not_an_execroot_is_ignored(self):
        with tempfile.TemporaryDirectory() as root:
            os.makedirs(os.path.join(root, "out", "bin"))
            os.makedirs(os.path.join(
                root, "external", "+http_archive+google_styleguide"))
            os.symlink(os.path.join(root, "out", "bin"),
                       os.path.join(root, "bazel-bin"))
            self.assertIsNone(pinned_guides.find_pinned(root))

    def test_no_archive_is_none(self):
        with tempfile.TemporaryDirectory() as root:
            self.assertIsNone(pinned_guides.find_pinned(root))


class ExtractorTest(PinnedTest):

    def run_main(self, *args):
        out = io.StringIO()
        err = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            status = google_section.main(
                ["--pinned-file", os.path.join(self.pinned, "pyguide.md"),
                 "--pandoc", "unused"] + list(args))
        return status, out.getvalue(), err.getvalue()

    def test_it_prints_one_pinned_section(self):
        status, out, _ = self.run_main("python#s2.1-lint")
        self.assertEqual(0, status)
        self.assertIn("### 2.1 Lint", out)
        self.assertNotIn("Imports text.", out)

    def test_an_unknown_anchor_fails_and_names_the_sections(self):
        status, out, err = self.run_main("python#s9-nope")
        self.assertEqual(1, status)
        self.assertEqual("", out)
        self.assertIn("python#s9-nope", err)
        self.assertIn("s2.1-lint", err)

    def test_a_source_without_a_guide_fails(self):
        status, _, err = self.run_main("s2.1-lint")
        self.assertEqual(1, status)
        self.assertIn("<guide>#<anchor>", err)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]] + sys.argv[1:])
