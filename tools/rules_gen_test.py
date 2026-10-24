# SPDX-License-Identifier: MIT
"""Self-check of the rule-file generator (tools/rules_gen.py).

Fixture trees hold a few rule files and a section template; the generator
must write the authors' guide page, the authors' index, one index per
reviewer kind (only the rules no check enforces) and the table of checked
rules, and `--check` must tell a current tree from a stale one.
"""

import os
import sys
import tempfile
import unittest

import rules_gen


def write(root, path, text=""):
    full = os.path.join(root, path)
    os.makedirs(os.path.dirname(full), exist_ok=True)
    with open(full, "w", encoding="utf-8") as f:
        f.write(text)


def read(root, path):
    with open(os.path.join(root, path), encoding="utf-8") as f:
        return f.read()


def rule_text(name, section="1.1", order=10, layout="block",
              audience="[author, style-review]", mechanized="none",
              title=None, body="The rule.\n", kind="local",
              strength="rule"):
    return (
        "---\n"
        "id: rule-%s\n" % name +
        "kind: %s\n" % kind +
        "mechanized: %s\n" % mechanized +
        "audience: %s\n" % audience +
        "strength: %s\n" % strength +
        "section: %s\n" % section +
        "order: %d\n" % order +
        "layout: %s\n" % layout +
        "title: %s\n" % (title or name.replace("-", " ").capitalize()) +
        "---\n\n" + body)


TEMPLATE = (
    "# Style\n\nIntroduction.\n\n"
    "## 1.1 First section\n\n<!-- rules: 1.1 -->\n\n"
    "## 1.2 Second section\n\nA lead-in.\n\n<!-- rules: 1.2 -->\n\n"
    "## Appendix\n\nA table.\n")


def fixture(root):
    write(root, "docs/rules/style/_sections.md", TEMPLATE)
    write(root, "docs/rules/style/alpha.md",
          rule_text("alpha", order=20, body="**Alpha** is first.\n"))
    write(root, "docs/rules/style/beta.md",
          rule_text("beta", order=30, layout="bullet",
                    body="**Beta** is a bullet\nthat continues.\n\n"
                    "    code\n"))
    write(root, "docs/rules/style/gamma.md",
          rule_text("gamma", order=40, layout="bullet",
                    mechanized="//tools:gamma_test",
                    audience="[author, style-review, correctness]",
                    body="**Gamma** is checked.\n"))
    write(root, "docs/rules/style/delta.md",
          rule_text("delta", section="1.2", order=10,
                    audience="[author, correctness]",
                    body="**Delta** starts the second section.\n"))


class GenerateTest(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name
        fixture(self.root)
        self.rules, self.problems = rules_gen.read_rules(self.root)
        self.out = rules_gen.generate(self.root)

    def tearDown(self):
        self.dir.cleanup()

    def test_a_good_tree_has_no_problems(self):
        self.assertEqual([], self.problems)
        self.assertEqual(4, len(self.rules))

    def test_the_guide_page_follows_the_template_and_the_order_fields(self):
        page = self.out["docs/style.md"]
        self.assertTrue(page.startswith(rules_gen.HEADER + "\n\n# Style\n"))
        positions = [page.index(s) for s in (
            "## 1.1 First section", "**Alpha** is first.", "**Beta**",
            "**Gamma**", "## 1.2 Second section", "A lead-in.",
            "**Delta**", "## Appendix")]
        self.assertEqual(sorted(positions), positions)
        self.assertNotIn("<!-- rules:", page)

    def test_bullets_are_a_list_and_blocks_are_paragraphs(self):
        page = self.out["docs/style.md"]
        self.assertIn(
            "**Alpha** is first.\n\n"
            "- **Beta** is a bullet\n  that continues.\n\n      code\n"
            "- **Gamma** is checked.\n\n"
            "## 1.2", page)

    def test_the_front_matter_is_not_in_the_page(self):
        self.assertNotIn("kind: local", self.out["docs/style.md"])

    def test_the_authors_index_links_every_rule_by_section(self):
        index = self.out["docs/rules/authors-guide.md"]
        self.assertTrue(index.startswith(rules_gen.HEADER + "\n"))
        self.assertIn("## 1.1 First section\n", index)
        self.assertIn("[Alpha](/docs/rules/style/alpha.md)", index)
        self.assertIn("[Gamma](/docs/rules/style/gamma.md)", index)
        self.assertIn("## 1.2 Second section\n", index)
        self.assertLess(index.index("[Alpha]"), index.index("[Beta]"))
        self.assertLess(index.index("## 1.2 Second section"),
                        index.index("[Delta]"))

    def test_a_reviewer_index_holds_only_unchecked_rules_of_its_kind(self):
        style = self.out["docs/rules/reviewer-style-review.md"]
        self.assertIn("[Alpha](/docs/rules/style/alpha.md)", style)
        self.assertIn("[Beta](/docs/rules/style/beta.md)", style)
        self.assertNotIn("Gamma", style)
        self.assertNotIn("Delta", style)
        correctness = self.out["docs/rules/reviewer-correctness.md"]
        self.assertIn("[Delta](/docs/rules/style/delta.md)", correctness)
        self.assertNotIn("Gamma", correctness)
        self.assertNotIn("Alpha", correctness)

    def test_no_index_for_a_kind_no_rule_names(self):
        self.assertNotIn("docs/rules/reviewer-protocol.md", self.out)
        self.assertNotIn("docs/rules/reviewer-author.md", self.out)

    def test_the_checked_table_maps_rule_to_check(self):
        table = self.out["docs/rules/mechanized.md"]
        self.assertIn(
            "| [Gamma](/docs/rules/style/gamma.md) | `//tools:gamma_test` |",
            table)
        self.assertNotIn("Alpha", table)

    def test_every_generated_file_says_it_is_generated(self):
        for path, text in self.out.items():
            with self.subTest(path=path):
                self.assertTrue(text.startswith(rules_gen.HEADER), path)

    def test_generated_lines_fit_in_80_columns(self):
        write(self.root, "docs/rules/style/long.md",
              rule_text("long", title="A title long enough that the "
                        "generated bullet has to wrap onto a second line"))
        out = rules_gen.generate(self.root)
        for path in ("docs/rules/authors-guide.md",
                     "docs/rules/reviewer-style-review.md"):
            for line in out[path].splitlines():
                self.assertLessEqual(len(line), 80, line)

    def test_a_tree_without_rule_files_generates_nothing(self):
        with tempfile.TemporaryDirectory() as empty:
            write(empty, "docs/style.md", "# Style\n")
            self.assertEqual({}, rules_gen.generate(empty))


class ProblemTest(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name
        fixture(self.root)

    def tearDown(self):
        self.dir.cleanup()

    def problems(self):
        return rules_gen.read_rules(self.root)[1]

    def test_a_file_without_front_matter_is_reported(self):
        write(self.root, "docs/rules/style/bare.md", "Just text.\n")
        problems = self.problems()
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/rules/style/bare.md: has no front matter",
                      problems[0])

    def test_a_missing_key_is_reported(self):
        write(self.root, "docs/rules/style/short.md",
              "---\nid: rule-short\nkind: local\n---\n\nText.\n")
        problems = self.problems()
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/rules/style/short.md: front matter lacks "
                      "audience, layout, mechanized, order, section, "
                      "strength, title", problems[0])

    def test_an_unknown_key_kind_audience_or_strength_is_reported(self):
        cases = {
            "colour: red": "unknown key colour",
            "kind: maybe": "kind maybe",
            "strength: firm": "strength firm",
            "audience: [author, janitor]": "audience janitor",
            "layout: table": "layout table",
            "order: first": "order first",
        }
        for line, expected in cases.items():
            with self.subTest(line=line):
                key = line.split(":")[0]
                text = rule_text("odd").splitlines()
                text = [l for l in text if not l.startswith(key + ":")]
                text.insert(1, line)
                write(self.root, "docs/rules/style/odd.md",
                      "\n".join(text) + "\n")
                problems = self.problems()
                self.assertEqual(1, len(problems), problems)
                self.assertIn(expected, problems[0])

    def test_an_id_that_is_not_the_file_name_is_reported(self):
        write(self.root, "docs/rules/style/other.md",
              rule_text("another"))
        problems = self.problems()
        self.assertEqual(1, len(problems), problems)
        self.assertIn("id rule-another is not rule-other", problems[0])

    def test_a_bracketed_title_stays_a_string(self):
        write(self.root, "docs/rules/style/attr.md",
              rule_text("attr", title="[[nodiscard]]"))
        rules, problems = rules_gen.read_rules(self.root)
        self.assertEqual([], problems)
        attr = [r for r in rules if r.name == "attr"][0]
        self.assertEqual("[[nodiscard]]", rules_gen.title(attr))
        index = rules_gen.generate(self.root)["docs/rules/authors-guide.md"]
        self.assertIn("[[[nodiscard]]](/docs/rules/style/attr.md)", index)

    def test_a_title_that_is_not_a_string_is_reported(self):
        fields, _ = rules_gen.parse_front_matter(rule_text("odd"))
        fields["title"] = ["a", "b"]
        problems = rules_gen.rule_problems("odd.md", "odd", fields)
        self.assertEqual(["odd.md: title is not a non-empty string"],
                         problems)

    def test_a_section_with_no_slot_is_reported(self):
        write(self.root, "docs/rules/style/lost.md",
              rule_text("lost", section="9.9"))
        problems = self.problems()
        self.assertEqual(1, len(problems), problems)
        self.assertIn("section 9.9 has no <!-- rules: 9.9 --> slot in "
                      "docs/rules/style/_sections.md", problems[0])

    def test_a_slot_used_twice_is_reported(self):
        write(self.root, "docs/rules/style/_sections.md",
              TEMPLATE + "<!-- rules: 1.1 -->\n")
        problems = self.problems()
        self.assertEqual(1, len(problems), problems)
        self.assertIn("slot 1.1 appears twice", problems[0])

    def test_a_file_name_outside_lowercase_digits_and_hyphens_is_reported(
            self):
        write(self.root, "docs/rules/style/Bad_name.md",
              rule_text("Bad_name"))
        problems = self.problems()
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/rules/style/Bad_name.md: the file name is not "
                      "lowercase letters, digits and hyphens", problems[0])

    def test_two_rules_with_one_section_and_order_are_reported(self):
        write(self.root, "docs/rules/style/twin.md",
              rule_text("twin", order=20, body="Twin.\n"))
        problems = self.problems()
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/rules/style/twin.md: section 1.1 order 20 is "
                      "also docs/rules/style/alpha.md's", problems[0])

    def test_a_topic_without_a_template_is_reported(self):
        os.remove(os.path.join(self.root, "docs/rules/style/_sections.md"))
        problems = self.problems()
        self.assertEqual(1, len(problems), problems)
        self.assertIn("docs/rules/style/_sections.md: is missing",
                      problems[0])


class CommandLineTest(unittest.TestCase):

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = self.dir.name
        fixture(self.root)

    def tearDown(self):
        self.dir.cleanup()

    def run_main(self, *args):
        return rules_gen.main(["--root", self.root] + list(args))

    def test_write_then_check_succeeds(self):
        self.assertEqual(0, self.run_main("--write"))
        self.assertTrue(read(self.root, "docs/style.md").startswith(
            rules_gen.HEADER))
        self.assertEqual(0, self.run_main("--check"))

    def test_check_fails_before_the_files_are_written(self):
        self.assertEqual(1, self.run_main("--check"))

    def test_check_fails_on_a_stale_file(self):
        self.run_main("--write")
        write(self.root, "docs/rules/mechanized.md", "edited by hand\n")
        self.assertEqual(1, self.run_main("--check"))

    def test_write_restores_a_stale_file(self):
        self.run_main("--write")
        write(self.root, "docs/rules/authors-guide.md", "edited by hand\n")
        self.assertEqual(0, self.run_main("--write"))
        self.assertEqual(0, self.run_main("--check"))

    def test_a_problem_in_a_rule_file_fails_both_modes(self):
        write(self.root, "docs/rules/style/bare.md", "Just text.\n")
        self.assertEqual(1, self.run_main("--write"))
        self.assertEqual(1, self.run_main("--check"))

    def test_a_reviewer_index_with_no_rule_is_stale_and_write_removes_it(
            self):
        write(self.root, "docs/rules/style/proto.md",
              rule_text("proto", order=50, audience="[protocol]"))
        self.assertEqual(0, self.run_main("--write"))
        index = "docs/rules/reviewer-protocol.md"
        self.assertTrue(os.path.isfile(os.path.join(self.root, index)))
        os.remove(os.path.join(self.root, "docs/rules/style/proto.md"))
        self.assertEqual(1, self.run_main("--check"))
        self.assertIn((index, "is generated from no rule"),
                      rules_gen.stale(self.root))
        self.assertEqual(0, self.run_main("--write"))
        self.assertFalse(os.path.isfile(os.path.join(self.root, index)))
        self.assertEqual(0, self.run_main("--check"))

    def test_one_mode_is_required(self):
        with self.assertRaises(SystemExit):
            self.run_main()


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]] + sys.argv[1:])
