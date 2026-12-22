# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Writes one stub rule file per section of the pinned Google style guides.

    bazel run //tools:google_stubs -- --write    (or --check)

Google's guides are law (docs/rules/style/google-is-law.md) and stay
single-sourced in the pinned copy (third_party/google_styleguide), so a stub
holds no text of a guide: a title and the link. Its front matter has
`kind: law`, the section's `source: <guide>#<anchor>`, and the `audience`,
`strength` and `mechanized` that docs/rules/google/audience.tsv assigns, by
hand, one row per section:

    <guide>#<anchor> TAB <audience>[,<audience>...] TAB <strength>
        [TAB <check>[,<check>...]]

The optional fourth field names the checks that enforce the whole section, in
the forms of a rule file's `mechanized:` (`//pkg:target`, `repo_shape:NAME`,
`style_matcher:NAME`); a check that covers one clause does not count. Absent
means `mechanized: none`. An empty fourth field, or an empty item in it, is a
problem; whether a check exists is repo_shape's `mechanized_labels`.

A section the table does not list gets an empty audience, which the
repo_shape check `stub_audience` reports. `--write` also rewrites the
indexes tools/rules_gen.py generates from the stubs.
"""

import argparse
import os
import re
import sys
import textwrap

import pinned_guides
import rules_gen

DIRECTORY = "docs/rules/google"
TABLE = DIRECTORY + "/audience.tsv"
COMMAND = "bazel run //tools:google_section -- "


def table_rows(root):
    """({source: (audience, strength)}, [problem]) of the audience table."""
    rows, problems = {}, []
    with open(os.path.join(root, TABLE), encoding="utf-8") as f:
        lines = f.read().splitlines()
    for number, line in enumerate(lines, 1):
        if not line.strip() or line.startswith("#"):
            continue
        fields = line.split("\t")
        where = "%s: line %d" % (TABLE, number)
        if len(fields) not in (3, 4):
            problems.append("%s: is not source, audience and strength "
                            "separated by tabs, then optionally checks" %
                            where)
            continue
        source, audience, strength = fields[:3]
        checks = fields[3].split(",") if len(fields) == 4 else []
        if len(fields) == 4 and not all(checks):
            problems.append("%s: mechanized checks %s has an empty name; "
                            "name the checks that enforce the whole "
                            "section, or drop the field" % (where, fields[3]))
            continue
        audience = [a for a in audience.split(",") if a]
        bad = [a for a in audience if a not in rules_gen.AUDIENCES]
        if not audience or bad:
            problems.append("%s: audience %s is not a list of %s" %
                            (where, ",".join(bad) or "(empty)",
                             ", ".join(rules_gen.AUDIENCES)))
        elif strength not in rules_gen.STRENGTHS:
            problems.append("%s: strength %s is not one of %s" %
                            (where, strength, ", ".join(rules_gen.STRENGTHS)))
        elif source in rows:
            problems.append("%s: %s is listed twice" % (where, source))
        else:
            rows[source] = (audience, strength, checks)
    return rows, problems


def stub_name(guide, section):
    """The stub's file name: the title's words for the Markdown guides, so
    that it reads as the section does even where upstream gives a heading
    another section's anchor (Python's 3.16.5 has `s3.17-main`); the C++
    guide's titles repeat, its ids do not."""
    words = section.anchor if guide == "cpp" else section.title
    return guide + "-" + re.sub(r"[^a-z0-9]+", "-", words.lower()).strip("-")


def escape(title):
    return title.replace("[", "\\[").replace("]", "\\]")


def mechanized_value(checks):
    """`none`, one label, or a list of labels, as a rule file writes them."""
    if not checks:
        return "none"
    if len(checks) == 1:
        return checks[0]
    return "[%s]" % ", ".join(checks)


def stub_text(guide, section, order, audience, strength, checks=()):
    _, guide_name, page = pinned_guides.GUIDES[guide]
    source = "%s#%s" % (guide, section.anchor)
    front = ("---\nid: rule-%s\nkind: law\nsource: %s\nmechanized: %s\n"
             "audience: [%s]\nstrength: %s\nsection: %s\norder: %d\n"
             "title: %s\n---\n\n" %
             (stub_name(guide, section), source, mechanized_value(checks),
              ", ".join(audience), strength, guide, order, section.title))
    sentence = "\n".join(textwrap.wrap(
        "%s, [%s][guide]." % (guide_name, escape(section.title)),
        width=rules_gen.WIDTH, break_long_words=False,
        break_on_hyphens=False))
    return (front + sentence + "\n\n[guide]: %s%s#%s\n\n"
            "Read the pinned copy with:\n\n```bash\n%s%s\n```\n" %
            (pinned_guides.LIVE_URL, page, section.anchor, COMMAND, source))


def generate(root, pinned):
    """({path: text} of every stub, [problem])."""
    rows, problems = table_rows(root)
    stubs, owners, listed = {}, {}, set()
    for guide in pinned_guides.GUIDES:
        for order, section in enumerate(
                pinned_guides.sections(pinned, guide), 1):
            source = "%s#%s" % (guide, section.anchor)
            listed.add(source)
            path = "%s/%s.md" % (DIRECTORY, stub_name(guide, section))
            if path in stubs:
                problems.append("%s: is the file of %s and %s; rename one "
                                "in tools/google_stubs.py" %
                                (path, owners[path], source))
                continue
            owners[path] = source
            audience, strength, checks = rows.get(source, ([], "rule", []))
            stubs[path] = stub_text(guide, section, order, audience, strength,
                                    checks)
    problems += ["%s: names %s, which is not a section of the pinned copy; "
                 "delete the row" % (TABLE, source)
                 for source in sorted(set(rows) - listed)]
    return stubs, problems


def stale(root, pinned):
    """[(path, reason)] for each stub that is missing, differs from what
    `generate` writes, or is for a section the pinned copy no longer has."""
    expected = generate(root, pinned)[0]
    found = []
    for path, text in sorted(expected.items()):
        if not os.path.isfile(os.path.join(root, path)):
            found.append((path, "is missing"))
        elif rules_gen.read_text(root, path) != text:
            found.append((path, "is stale"))
    directory = os.path.join(root, DIRECTORY)
    for name in sorted(os.listdir(directory)):
        path = "%s/%s" % (DIRECTORY, name)
        if (name.endswith(".md") and not name.startswith("_") and
                path not in expected):
            found.append((path, "is for no section of the pinned copy"))
    return found


def write(root, pinned):
    behind = stale(root, pinned)
    for path, text in generate(root, pinned)[0].items():
        with open(os.path.join(root, path), "w", encoding="utf-8") as f:
            f.write(text)
    for path, reason in behind:
        if reason == "is for no section of the pinned copy":
            os.remove(os.path.join(root, path))
    if not rules_gen.read_rules(root)[1]:
        rules_gen.write(root, rules_gen.generate(root))


def main(argv):
    parser = argparse.ArgumentParser(prog="google_stubs",
                                     description=__doc__)
    parser.add_argument("--root", default=os.environ.get(
        "BUILD_WORKSPACE_DIRECTORY", os.getcwd()))
    parser.add_argument("--pinned-file", required=True,
                        help="a file of the pinned archive (cppguide.html)")
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--write", action="store_true",
                      help="rewrite the stubs and the generated indexes")
    mode.add_argument("--check", action="store_true",
                      help="fail if a stub is not current")
    args = parser.parse_args(argv)
    pinned = os.path.dirname(os.path.abspath(args.pinned_file))
    problems = generate(args.root, pinned)[1]
    for message in problems:
        print(message)
    if problems:
        return 1
    if args.write:
        write(args.root, pinned)
        return 0
    behind = stale(args.root, pinned)
    for path, reason in behind:
        print("%s: %s; fix: bazel run //tools:google_stubs -- --write" %
              (path, reason))
    return 1 if behind else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
