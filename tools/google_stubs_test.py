# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Self-check of the Google stub generator (tools/google_stubs.py).

A fixture archive (see pinned_guides_fixture.py) and a fixture audience table
stand in for the pinned guides and docs/rules/google/audience.tsv. The
generator writes one stub rule file per section, with no text of the guide;
`--check` tells a current tree from a stale one.
"""

import contextlib
import io
import os
import sys
import tempfile
import unittest

import google_stubs
import pinned_guides_fixture
import repo_shape
import rules_gen

TABLE = (
    "# source <TAB> audience <TAB> strength\n"
    "cpp#Background\tauthor\tguidance\n"
    "cpp#Self_contained_Headers\tauthor,style-review\trule\n"
    "cpp#Naming\tauthor,style-review\trule\n"
    "python#s2-lang\tauthor,style-review\trule\n"
    "python#s2.1-lint\tauthor,style-review,correctness\trule\n"
    "python#s2.2-imports\tauthor,style-review\trule\n"
    "shell#s1-background\tauthor\tguidance\n"
    "shell#s1.1-which-shell\tauthor,style-review\trule\n")

SECTIONS = (
    "# Google's guides\n\nAttribution.\n\n"
    "## Google C++ Style Guide\n\n<!-- rules: cpp -->\n\n"
    "## Google Python Style Guide\n\n<!-- rules: python -->\n\n"
    "## Google Shell Style Guide\n\n<!-- rules: shell -->\n")


def write(root, path, text):
    full = os.path.join(root, path)
    os.makedirs(os.path.dirname(full), exist_ok=True)
    with open(full, "w", encoding="utf-8") as f:
        f.write(text)


def read(root, path):
    with open(os.path.join(root, path), encoding="utf-8") as f:
        return f.read()


class StubsTest(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = os.path.join(self.dir.name, "root")
        self.pinned = os.path.join(self.dir.name, "pinned")
        os.makedirs(self.pinned)
        pinned_guides_fixture.pinned_fixture(self.pinned)
        write(self.root, "docs/rules/google/_sections.md", SECTIONS)
        write(self.root, "docs/rules/google/audience.tsv", TABLE)

    def tearDown(self):
        self.dir.cleanup()

    def run_main(self, mode):
        with contextlib.redirect_stdout(io.StringIO()):
            return google_stubs.main(
                ["--root", self.root, "--pinned-file",
                 os.path.join(self.pinned, "cppguide.html"), mode])

    def generated(self):
        stubs, problems = google_stubs.generate(self.root, self.pinned)
        self.assertEqual([], problems)
        return stubs


class GenerateTest(StubsTest):

    def test_one_stub_per_section_of_the_three_guides(self):
        self.assertEqual(
            ["docs/rules/google/cpp-background.md",
             "docs/rules/google/cpp-naming.md",
             "docs/rules/google/cpp-self-contained-headers.md",
             "docs/rules/google/python-2-1-lint.md",
             "docs/rules/google/python-2-2-imports.md",
             "docs/rules/google/python-2-python-language-rules.md",
             "docs/rules/google/shell-background.md",
             "docs/rules/google/shell-which-shell-to-use.md"],
            sorted(self.generated()))

    def test_a_stub_has_the_front_matter_the_table_gives(self):
        text = self.generated()["docs/rules/google/python-2-1-lint.md"]
        fields, _ = rules_gen.parse_front_matter(text)
        self.assertEqual("rule-python-2-1-lint", fields["id"])
        self.assertEqual("law", fields["kind"])
        self.assertEqual("python#s2.1-lint", fields["source"])
        self.assertEqual([], fields["mechanized"])
        self.assertEqual(["author", "style-review", "correctness"],
                         fields["audience"])
        self.assertEqual("rule", fields["strength"])
        self.assertEqual("python", fields["section"])
        self.assertEqual("2.1 Lint", fields["title"])

    def test_order_is_the_position_in_the_guide(self):
        stubs = self.generated()
        order = {name: int(rules_gen.parse_front_matter(text)[0]["order"])
                 for name, text in stubs.items()}
        names = ["docs/rules/google/cpp-" + n + ".md" for n in (
            "background", "self-contained-headers", "naming")]
        self.assertLess(order[names[0]], order[names[1]])
        self.assertLess(order[names[1]], order[names[2]])

    def test_the_strength_comes_from_the_table(self):
        text = self.generated()["docs/rules/google/cpp-background.md"]
        self.assertEqual("guidance",
                         rules_gen.parse_front_matter(text)[0]["strength"])

    def test_a_stub_holds_a_title_and_the_link_and_no_text_of_the_guide(self):
        text = self.generated()[
            "docs/rules/google/cpp-self-contained-headers.md"]
        body = rules_gen.parse_front_matter(text)[1]
        self.assertIn("Self-contained & Headers", body)
        self.assertIn(
            "https://google.github.io/styleguide/cppguide.html"
            "#Self_contained_Headers", body)
        self.assertIn(
            "bazel run //tools:google_section -- cpp#Self_contained_Headers",
            body)
        for copied in ("All header files", "Decision text", "Intro text"):
            self.assertNotIn(copied, text)

    def test_the_stub_fence_names_its_language(self):
        # markdown_form refuses a code fence with no language.
        text = self.generated()[
            "docs/rules/google/cpp-self-contained-headers.md"]
        self.assertIn("```bash\nbazel run //tools:google_section", text)

    def test_the_python_and_shell_links_name_their_guide_pages(self):
        stubs = self.generated()
        self.assertIn(
            "https://google.github.io/styleguide/pyguide.html#s2.1-lint",
            stubs["docs/rules/google/python-2-1-lint.md"])
        self.assertIn(
            "https://google.github.io/styleguide/shellguide.html"
            "#s1.1-which-shell",
            stubs["docs/rules/google/shell-which-shell-to-use.md"])

    def test_a_section_with_no_table_row_gets_an_empty_audience(self):
        write(self.root, "docs/rules/google/audience.tsv",
              TABLE.replace("cpp#Naming\tauthor,style-review\trule\n", ""))
        text = self.generated()["docs/rules/google/cpp-naming.md"]
        fields, _ = rules_gen.parse_front_matter(text)
        self.assertEqual([], fields["audience"])
        self.assertEqual("rule", fields["strength"])

    def test_a_table_row_for_a_section_that_is_gone_is_a_problem(self):
        write(self.root, "docs/rules/google/audience.tsv",
              TABLE + "cpp#Gone\tauthor\trule\n")
        _, problems = google_stubs.generate(self.root, self.pinned)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("audience.tsv", problems[0])
        self.assertIn("cpp#Gone", problems[0])

    def test_a_malformed_table_row_is_a_problem(self):
        write(self.root, "docs/rules/google/audience.tsv",
              TABLE + "cpp#Naming\tteacher\trule\n")
        _, problems = google_stubs.generate(self.root, self.pinned)
        self.assertTrue(any("teacher" in p for p in problems), problems)

    def table_with_checks(self, checks):
        return TABLE.replace("cpp#Naming\tauthor,style-review\trule\n",
                             "cpp#Naming\tauthor,style-review\trule\t%s\n"
                             % checks)

    def test_a_check_in_the_fourth_field_is_the_stubs_mechanized_label(self):
        write(self.root, "docs/rules/google/audience.tsv",
              self.table_with_checks("//tools:format_test"))
        text = self.generated()["docs/rules/google/cpp-naming.md"]
        self.assertIn("\nmechanized: //tools:format_test\n", text)
        fields, _ = rules_gen.parse_front_matter(text)
        self.assertEqual(["//tools:format_test"], fields["mechanized"])

    def test_several_checks_are_written_as_a_list(self):
        write(self.root, "docs/rules/google/audience.tsv",
              self.table_with_checks(
                  "repo_shape:long_lines,//tools:format_test"))
        text = self.generated()["docs/rules/google/cpp-naming.md"]
        self.assertIn(
            "\nmechanized: [repo_shape:long_lines, //tools:format_test]\n",
            text)
        fields, _ = rules_gen.parse_front_matter(text)
        self.assertEqual(["repo_shape:long_lines", "//tools:format_test"],
                         fields["mechanized"])

    def test_an_empty_fourth_field_is_a_problem(self):
        write(self.root, "docs/rules/google/audience.tsv",
              self.table_with_checks(""))
        _, problems = google_stubs.generate(self.root, self.pinned)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("audience.tsv", problems[0])
        self.assertIn("mechanized", problems[0])

    def test_an_empty_item_in_the_checks_is_a_problem(self):
        write(self.root, "docs/rules/google/audience.tsv",
              self.table_with_checks(
                  "//tools:format_test,,repo_shape:long_lines"))
        _, problems = google_stubs.generate(self.root, self.pinned)
        self.assertEqual(1, len(problems), problems)
        self.assertIn("mechanized", problems[0])

    def test_two_sections_with_one_file_name_are_a_problem(self):
        write(self.pinned, "cppguide.html",
              '<h2 id="Foo_Bar">A</h2><h2 id="Foo-Bar">B</h2>')
        _, problems = google_stubs.generate(self.root, self.pinned)
        self.assertTrue(
            any("cpp-foo-bar.md" in p and "Foo-Bar" in p for p in problems),
            problems)

    def test_a_stub_line_over_80_columns_is_a_link_definition_or_code(self):
        write(self.root, "docs/rules/google/audience.tsv", "# none\n")
        write(self.pinned, "cppguide.html",
              '<h2 id="A_section_with_a_very_long_anchor_that_the_live_guide'
              '_links_to_by_name">A very long title that wraps the sentence '
              'of its stub over two lines</h2>')
        long_lines, exempt = [], 0
        for text in self.generated().values():
            body = rules_gen.parse_front_matter(text)[1]
            for _, line, prose in repo_shape.unfenced_lines(body, True):
                if len(line) <= 80:
                    continue
                if prose and repo_shape.long_line(line, True):
                    long_lines.append(line)
                else:
                    exempt += 1
        self.assertEqual([], long_lines)
        self.assertGreater(exempt, 0)

    def test_a_stub_is_named_for_its_title_not_an_anchor_upstream_swapped(
            self):
        write(self.root, "docs/rules/google/audience.tsv", "# none\n")
        write(self.pinned, "pyguide.md",
              '<a id="s3.17-main"></a>\n\n### 3.16.5 Mathematical Notation\n'
              '\n<a id="main"></a>\n\n### 3.17 Main\n')
        stubs = self.generated()
        math = rules_gen.parse_front_matter(
            stubs["docs/rules/google/python-3-16-5-mathematical-notation.md"]
        )[0]
        self.assertEqual("python#s3.17-main", math["source"])
        main = rules_gen.parse_front_matter(
            stubs["docs/rules/google/python-3-17-main.md"])[0]
        self.assertEqual("python#main", main["source"])
        self.assertEqual("3.17 Main", main["title"])

    def test_the_stubs_are_valid_rule_files_in_the_generated_indexes(self):
        for name, text in self.generated().items():
            write(self.root, name, text)
        rules, problems = rules_gen.read_rules(self.root)
        self.assertEqual([], problems)
        self.assertEqual(8, len(rules))
        index = rules_gen.generate(self.root)[
            "docs/rules/reviewer-correctness.md"]
        self.assertIn("## Google Python Style Guide", index)
        self.assertIn("[2.1 Lint](/docs/rules/google/python-2-1-lint.md)",
                      index)
        self.assertNotIn("Naming", index)
        authors = rules_gen.generate(self.root)["docs/rules/authors-guide.md"]
        self.assertIn("[Background](/docs/rules/google/cpp-background.md)"
                      " (guidance)", authors)


class CommandLineTest(StubsTest):

    def test_check_fails_before_the_stubs_are_written(self):
        self.assertEqual(1, self.run_main("--check"))

    def test_write_then_check_succeeds(self):
        self.assertEqual(0, self.run_main("--write"))
        self.assertEqual(0, self.run_main("--check"))
        self.assertTrue(os.path.isfile(os.path.join(
            self.root, "docs/rules/google/cpp-naming.md")))

    def test_check_fails_on_a_stub_edited_by_hand(self):
        self.run_main("--write")
        write(self.root, "docs/rules/google/cpp-naming.md", "edited\n")
        self.assertEqual(1, self.run_main("--check"))
        self.assertEqual(0, self.run_main("--write"))
        self.assertEqual(0, self.run_main("--check"))

    def test_a_stub_of_a_section_that_is_gone_is_stale_and_removed(self):
        self.run_main("--write")
        write(self.pinned, "cppguide.html",
              pinned_guides_fixture.CPP.replace("Naming", "Renamed"))
        stale = google_stubs.stale(self.root, self.pinned)
        self.assertIn(("docs/rules/google/cpp-naming.md",
                       "is for no section of the pinned copy"), stale)
        self.assertEqual(1, self.run_main("--check"))
        self.assertEqual(1, self.run_main("--write"))
        write(self.root, "docs/rules/google/audience.tsv",
              TABLE.replace("cpp#Naming", "cpp#Renamed"))
        self.assertEqual(0, self.run_main("--write"))
        self.assertFalse(os.path.exists(os.path.join(
            self.root, "docs/rules/google/cpp-naming.md")))
        self.assertEqual(0, self.run_main("--check"))

    def test_a_problem_fails_both_modes(self):
        write(self.root, "docs/rules/google/audience.tsv",
              TABLE + "cpp#Gone\tauthor\trule\n")
        self.assertEqual(1, self.run_main("--write"))
        self.assertEqual(1, self.run_main("--check"))

    def test_one_mode_is_required(self):
        with self.assertRaises(SystemExit), contextlib.redirect_stderr(
                io.StringIO()):
            google_stubs.main(["--root", self.root])


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]] + sys.argv[1:])
