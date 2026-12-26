# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Generates the rule guides and indexes from the rule files.

A rule is one Markdown file, docs/rules/<topic>/<name>.md, with front matter
(a small YAML subset: `key: value`, and `[a, b]` for the list keys
`mechanized`, `audience`, `slice`, `waits_for`, `who` and `exception_to`; any
other value is a string):

- id: `rule-<name>`, the file name with a prefix;
- kind: local, enforces, overrides or law;
- mechanized: `none`, or the checks that enforce the whole rule (a check
  that covers one clause of it does not make it mechanized: the rule would
  drop out of the reviewer indexes), each one of
  `//pkg:target` (a Bazel target), `repo_shape:<check>` or
  `style_matcher:<name>`;
- audience: who reads the rule (author, style-review, fact-check,
  correctness, protocol, orchestrator, rules);
- slice: optional, the reviewer slices the rule is in (a list of names, each
  with a template docs/rules/slices/_NAME.md; see below);
- strength: rule or guidance;
- purpose, who and applies_when: optional, but all three or none. Why the
  rule exists, in russ's words with their date where there are any, and `Not
  stated.` where no reason was recorded, never a guess; whom it binds (a list
  of everyone, session, integration or worker); and what an agent is about
  to do when it needs the rule, in a sentence;
- exception_to: optional, the ids of the rules this one is an exception to;
- waits_for: optional, the open follow-up rows whose work changes this rule's
  text (a list; repo_shape's rule_waits refuses a row that is closed);
- section and order: where the rule sits in the guide page (the section key
  names a `<!-- rules: KEY -->` slot of docs/rules/<topic>/_sections.md; rules
  of one slot are in `order`);
- layout: `block` (a paragraph or more) or `bullet` (a list item);
- title: a short name for the indexes;
- index, index_order, and `index_text` or `index_with`: the topic index
  (code, process, protocol, style or tests; docs/rules/index-<name>.md) the
  rule is in, its place there, and its line. A line is the `index_text` of
  its lead rule, then the links of the lead and of the rules whose
  `index_with` is the lead's name, in `index_order`; a line's place is its
  lead's. Text that ends in a colon leads a list (`TEXT [a](..) note, [b](..)
  note.`), other text is followed by the links. A link is labelled with its
  topic (`style 1.8` for a style section, `design`, `process`, `AGENTS.md`,
  ...) or, in a list, with the rule's title; `index_label` replaces the label
  and `index_note` follows the link. Once a tree has an index template every
  rule needs the keys;
- the topic indexes are written from the templates docs/rules/_index-<name>.md:
  the text around the list, which stands where the `<!-- index list -->` line
  is.

A slice is a named set of rules one reviewer checks in full (F577,
docs/plan/notes/review-without-sampling-2026-11-05.md, part 2). Its template,
docs/rules/slices/_NAME.md, is written by hand: front matter with
`applies_to` (a list of path globs, matched against the paths a change
touches) and `screen` (`unscreened`, until a slice has passed a screen), then
a short text saying what the slice covers. The directory is not a topic.

A stub is a rule file of a topic with no guide page (docs/rules/google/): it
has `source: <guide>#<anchor>` (a section of a pinned external guide) in
place of `layout`, `kind: law`, and a body that is a title and a link. Its
`section` is a slot for the guide and its `order` the section's place in it.
Its audience may be empty here, for the repo_shape check `stub_audience` to
report, so that a re-pin that adds sections is not mistaken for a malformed
rule file.

The body (the text after the front matter) is the rule exactly as it reads in
the guide, down to a `<!-- background -->` line if it has one: what stands
below is on no page, for a reader who opens the file. A rule a check enforces
is one line above it (CHECKED_RULE_CHARS), since agents have limited context
and a check speaks when it is broken (russ, 2026-12-22); no index and no
authors' guide lists it.
So `mechanized` names a check only if it refuses every breach of the rule: one
that refuses a part is named in the rule's text, and the rule stays `none`.

From the rule files this writes, in `--write` mode, and compares
with the committed files, in `--check` mode:

- the topic's guide page (docs/style.md for the style rules, the document the
  rules were moved out of for the others; a topic with no page, GUIDES[topic]
  None, has none): the section template with each slot replaced by its rules;
- docs/rules/authors-guide.md: a link to each rule an author follows, by
  section;
- docs/rules/reviewer-<audience>.md: the rules of that audience that no
  check enforces (the orchestrator's rules are read through index-process.md
  and have no reviewer index);
- docs/rules/index-<name>.md: each topic index, from its template;
- docs/rules/mechanized.md: each rule with the checks that enforce it;
- docs/rules/when.md: when each rule applies, for the rules with
  `applies_when`;
- docs/rules/slices/NAME.md: for each slice template, the template's text, the
  full text of each rule that names the slice (by rule id) and the report the
  slice's reviewer answers with. It is the reviewer's whole rule set.

`bazel run //tools:rules_gen -- --write` rewrites them.
"""

import argparse
import collections
import os
import re
import sys
import textwrap

ALL_RULES = "the rule files under docs/rules/"
RULES_DIR = "docs/rules"
TEMPLATE_NAME = "_sections.md"
GUIDES = {"style": "docs/style.md", "google": None, "agents": None,
          "design": "docs/design.md", "licenses": "docs/licenses.md",
          "process": "docs/plan/process.md",
          "orchestrator": "docs/plan/orchestrator.md"}
TOPIC_LABELS = {"style": "style", "agents": "AGENTS.md", "design": "design",
                "licenses": "licenses", "process": "process",
                "orchestrator": "orchestrator"}
NUMBERED_TOPICS = ("style",)
AUTHORS_GUIDE = "docs/rules/authors-guide.md"
MECHANIZED_TABLE = "docs/rules/mechanized.md"
USE_INDEX = "docs/rules/when.md"
REVIEWER_INDEX = "docs/rules/reviewer-%s.md"
REVIEWER_RE = re.compile(r"docs/rules/reviewer-[a-z-]+\.md$")
INDEX_TEMPLATE = RULES_DIR + "/_index-%s.md"
INDEX_PAGE = RULES_DIR + "/index-%s.md"
INDEX_TEMPLATE_RE = re.compile(r"^_index-([a-z0-9-]+)\.md$")
INDEX_SLOT = "<!-- index list -->"
SLICES_DIR = RULES_DIR + "/slices"
SLICE_TEMPLATE_RE = re.compile(r"^_([a-z0-9-]+)\.md$")
SLICE_PAGE = SLICES_DIR + "/%s.md"
SCREENS = ("unscreened",)
SLICE_REQUIRED = ("applies_to", "screen")
WRITE_COMMAND = "bazel run //tools:rules_gen -- --write"

KINDS = ("local", "enforces", "overrides", "law")
STRENGTHS = ("rule", "guidance")
AUDIENCES = ("author", "style-review", "fact-check", "correctness",
             "protocol", "orchestrator", "rules")
NO_REVIEWER_INDEX = ("author", "orchestrator")
INDEX_KEYS = ("index", "index_order", "index_text", "index_with",
              "index_label", "index_note")
LAYOUTS = ("block", "bullet")
# Why a rule exists, whom it binds and when: a rule has all three or none.
USE_KEYS = ("purpose", "who", "applies_when")
WHO = ("everyone", "session", "integration", "worker")
# A ruling credited to russ, and its date.
RUSS_RE = re.compile(r"\bruss\b")
DATE_RE = re.compile(r"\b\d{4}-\d\d-\d\d\b")
REQUIRED = ("id", "kind", "mechanized", "audience", "strength", "section",
            "order", "layout", "title")
STUB_REQUIRED = ("id", "kind", "source", "mechanized", "audience", "strength",
                 "section", "order", "title")
LIST_KEYS = ("mechanized", "audience", "slice", "applies_to", "waits_for",
             "who", "exception_to")
SOURCE_RE = re.compile(r"^[a-z]+#[^\s#]+$")
NAME_RE = re.compile(r"^[a-z0-9-]+$")
SLOT_RE = re.compile(r"^<!-- rules: (\S+) -->$")
CODE_SPAN_RE = re.compile(r"(`+)(?!`).+?(?<!`)\1(?!`)")
LINK_RE = re.compile(r"\[[^\]\n]*\]\([^)\s]*\)")
UNBREAKABLE_SPACE = "\0"
# What stands below this line of a rule file is for a reader who opens the
# file (from a check's failure message, say), and is on no generated page.
BACKGROUND = "<!-- background -->"
# The most characters of a rule a check enforces: agents have limited context,
# and the check speaks when the rule is broken (russ, 2026-12-22).
CHECKED_RULE_CHARS = 200
WIDTH = 80

Rule = collections.namedtuple("Rule", "path topic name fields body")
Slice = collections.namedtuple("Slice", "path name fields body")


def rule_id(rule):
    return rule.fields["id"]


def title(rule):
    return rule.fields["title"]


def checks(rule):
    return rule.fields["mechanized"]


def shown(rule):
    """The rule's text as the pages have it: all of it above BACKGROUND, and
    a link to its file if it has a background."""
    text, found, _ = rule.body.partition(BACKGROUND)
    link = " [details](/%s)" % rule.path if found else ""
    return text.rstrip("\n") + link + "\n"


def body_problems(path, fields, body):
    """What is wrong with the length of one rule's text."""
    text = body.split(BACKGROUND, 1)[0].strip()
    if not text:
        return ["%s: has no text above its background" % path]
    if (fields["mechanized"] and "source" not in fields and
            len(text) > CHECKED_RULE_CHARS):
        return ["%s: a check enforces this rule, so its text is one line of "
                "at most %d characters; put the rest below a %s line" %
                (path, CHECKED_RULE_CHARS, BACKGROUND)]
    return []


def parse_front_matter(text):
    """(fields, body) of a rule file; ValueError if it has no front matter.

    A value is a string, or for the LIST_KEYS a list of strings (`none` is
    the empty list for `mechanized`).
    """
    if not text.startswith("---\n"):
        raise ValueError("has no front matter")
    end = text.find("\n---\n", 3)
    if end < 0:
        raise ValueError("has no front matter")
    fields = {}
    for line in text[4:end].splitlines():
        key, separator, value = line.partition(": ")
        if not separator:
            key, separator, value = line.partition(":")
        key, value = key.strip(), value.strip()
        if not key or not separator:
            raise ValueError("has a front matter line %r that is not "
                             "'key: value'" % line)
        if key in fields:
            raise ValueError("has the front matter key %s twice" % key)
        if key in LIST_KEYS:
            if value.startswith("[") and value.endswith("]"):
                value = [v.strip() for v in value[1:-1].split(",")
                         if v.strip()]
            else:
                value = [] if value == "none" else [value]
        fields[key] = value
    body = text[end + len("\n---\n"):]
    return fields, body[1:] if body.startswith("\n") else body


def rule_problems(path, name, fields):
    """What is wrong with the front matter of one rule file."""
    stub = "source" in fields
    required = STUB_REQUIRED if stub else REQUIRED
    missing = sorted(set(required) - set(fields))
    if missing:
        return ["%s: front matter lacks %s" % (path, ", ".join(missing))]
    problems = []
    if not NAME_RE.match(name):
        problems.append("%s: the file name is not lowercase letters, digits "
                        "and hyphens" % path)
    allowed = set(required) | (set() if stub else set(INDEX_KEYS) |
                               {"slice", "waits_for", "exception_to"} |
                               set(USE_KEYS))
    for key in sorted(set(fields) - allowed):
        problems.append("%s: unknown key %s" % (path, key))
    if fields["id"] != "rule-" + name:
        problems.append("%s: id %s is not rule-%s" %
                        (path, fields["id"], name))
    checked = [("kind", KINDS), ("strength", STRENGTHS)]
    if stub:
        checked[0] = ("kind", ("law",))
        if not SOURCE_RE.match(fields["source"]):
            problems.append("%s: source %s is not <guide>#<anchor>" %
                            (path, fields["source"]))
    else:
        checked.append(("layout", LAYOUTS))
    for key, allowed in checked:
        if fields[key] not in allowed:
            problems.append("%s: %s %s is not one of %s" %
                            (path, key, fields[key], ", ".join(allowed)))
    audience = fields["audience"]
    if not audience and not stub:
        problems.append("%s: audience is empty" % path)
    for each in audience:
        if each not in AUDIENCES:
            problems.append("%s: audience %s is not one of %s" %
                            (path, each, ", ".join(AUDIENCES)))
    if not fields["order"].isdigit():
        problems.append("%s: order %s is not a number" %
                        (path, fields["order"]))
    if "index_text" in fields and "index_with" in fields:
        problems.append("%s: has both index_text and index_with" % path)
    if not fields.get("index_order", "0").isdigit():
        problems.append("%s: index_order %s is not a number" %
                        (path, fields["index_order"]))
    if not fields["section"] or " " in fields["section"]:
        problems.append("%s: section %r is not a slot key" %
                        (path, fields["section"]))
    if not isinstance(fields["title"], str) or not fields["title"]:
        problems.append("%s: title is not a non-empty string" % path)
    return problems + use_problems(path, fields)


def use_problems(path, fields):
    """What is wrong with the USE_KEYS of one rule file."""
    present = [key for key in USE_KEYS if key in fields]
    if not present:
        return []
    missing = [key for key in USE_KEYS if key not in fields]
    if missing:
        return ["%s: has %s but lacks %s" % (path, ", ".join(present),
                                             ", ".join(missing))]
    problems = ["%s: %s is empty" % (path, key)
                for key in USE_KEYS if not fields[key]]
    problems += ["%s: who %s is not one of %s" % (path, one, ", ".join(WHO))
                 for one in fields["who"] if one not in WHO]
    if (RUSS_RE.search(fields["purpose"]) and
            not DATE_RE.search(fields["purpose"])):
        problems.append("%s: purpose names russ with no date" % path)
    return problems


def topic_dirs(root):
    base = os.path.join(root, RULES_DIR)
    if not os.path.isdir(base):
        return []
    return sorted(name for name in os.listdir(base)
                  if os.path.isdir(os.path.join(base, name)) and
                  RULES_DIR + "/" + name != SLICES_DIR)


def read_text(root, path):
    with open(os.path.join(root, path), encoding="utf-8") as f:
        return f.read()


def template_slots(text):
    """(slot keys in order, repeated keys, {key: the heading above it})."""
    keys, repeated, headings = [], [], {}
    heading = ""
    for line in text.splitlines():
        if line.startswith("#"):
            heading = line.lstrip("#").strip()
        match = SLOT_RE.match(line)
        if match:
            if match.group(1) in headings:
                repeated.append(match.group(1))
            keys.append(match.group(1))
            headings[match.group(1)] = heading
    return keys, repeated, headings


def index_templates(root):
    """{name: path} of the topic index templates, docs/rules/_index-NAME.md."""
    base = os.path.join(root, RULES_DIR)
    if not os.path.isdir(base):
        return {}
    found = {}
    for name in sorted(os.listdir(base)):
        match = INDEX_TEMPLATE_RE.match(name)
        if match:
            found[match.group(1)] = "%s/%s" % (RULES_DIR, name)
    return found


def index_key(rule):
    return (int(rule.fields["index_order"]), rule_id(rule))


def index_problems(root, rules):
    """What is wrong with the index keys of the rules and with the index
    templates: a rule has them all once a tree has a template, names a
    template, and is the lead of a line or joins one of its own index."""
    templates = index_templates(root)
    problems = ["%s: has no %s line" % (path, INDEX_SLOT)
                for path in templates.values()
                if INDEX_SLOT not in read_text(root, path).split("\n")]
    leads = {r.name: r for r in rules
             if "index_text" in r.fields and "index" in r.fields}
    placed = {}
    for rule in rules:
        fields = rule.fields
        if "source" in fields:
            continue
        missing = [key for key in ("index", "index_order") if
                   key not in fields]
        if "index_text" not in fields and "index_with" not in fields:
            missing.append("index_text or index_with")
        # A rule with all three keys missing is not indexed on purpose,
        # which is an error only once some index template exists; one with
        # some of the keys is a half-written line, an error always.
        if missing and (templates or len(missing) < 3):
            problems.append("%s: front matter lacks %s" %
                            (rule.path, ", ".join(missing)))
            continue
        if not missing:
            name = fields["index"]
            if name not in templates:
                problems.append("%s: index %s has no %s" %
                                (rule.path, name, INDEX_TEMPLATE % name))
                continue
            place = (name, int(fields["index_order"]))
            if place in placed:
                problems.append("%s: index %s order %d is also %s's" %
                                (rule.path, place[0], place[1],
                                 placed[place]))
            else:
                placed[place] = rule.path
        lead = leads.get(fields.get("index_with"))
        if "index_with" in fields and lead is None:
            problems.append("%s: index_with %s is not a rule with an "
                            "index_text" % (rule.path, fields["index_with"]))
        elif lead and lead.fields["index"] != fields["index"]:
            problems.append("%s: index_with %s is in index %s, not %s" %
                            (rule.path, lead.name, lead.fields["index"],
                             fields["index"]))
    return problems


def slice_templates(root):
    """{name: path} of the slice templates, docs/rules/slices/_NAME.md."""
    base = os.path.join(root, SLICES_DIR)
    if not os.path.isdir(base):
        return {}
    found = {}
    for name in sorted(os.listdir(base)):
        match = SLICE_TEMPLATE_RE.match(name)
        if match:
            found[match.group(1)] = "%s/%s" % (SLICES_DIR, name)
    return found


def read_slices(root):
    """({name: Slice}, [problem]) for the valid slice templates of the tree."""
    slices, problems = {}, []
    for name, path in slice_templates(root).items():
        try:
            fields, body = parse_front_matter(read_text(root, path))
        except ValueError as error:
            problems.append("%s: %s" % (path, error))
            continue
        missing = [k for k in SLICE_REQUIRED if k not in fields]
        found = (["%s: front matter lacks %s" % (path, ", ".join(missing))]
                 if missing else [])
        found += ["%s: unknown key %s" % (path, key)
                  for key in sorted(set(fields) - set(SLICE_REQUIRED))]
        if not missing:
            if not fields["applies_to"]:
                found.append("%s: applies_to is not a non-empty list" % path)
            if fields["screen"] not in SCREENS:
                found.append("%s: screen %s is not one of %s" %
                             (path, fields["screen"], ", ".join(SCREENS)))
        problems += found
        if not found:
            slices[name] = Slice(path, name, fields, body)
    return slices, problems


def slice_problems(root, rules):
    """The rules that name a slice with no template."""
    templates = slice_templates(root)
    return ["%s: slice %s has no %s/_%s.md" % (r.path, name, SLICES_DIR, name)
            for r in rules for name in r.fields.get("slice", [])
            if name not in templates]


def read_rules(root):
    """([Rule], [problem]) for every topic directory under docs/rules/."""
    rules, problems = [], []
    for topic in topic_dirs(root):
        directory = "%s/%s" % (RULES_DIR, topic)
        names = sorted(
            n[:-3] for n in os.listdir(os.path.join(root, directory))
            if n.endswith(".md") and not n.startswith("_"))
        if topic not in GUIDES:
            problems.append("%s: has no guide page (known topics: %s)" %
                            (directory, ", ".join(sorted(GUIDES))))
            continue
        template = "%s/%s" % (directory, TEMPLATE_NAME)
        if not os.path.isfile(os.path.join(root, template)):
            problems.append("%s: is missing" % template)
            continue
        keys, repeated, _ = template_slots(read_text(root, template))
        problems += ["%s: slot %s appears twice" % (template, key)
                     for key in repeated]
        placed = {}
        for name in names:
            path = "%s/%s.md" % (directory, name)
            try:
                fields, body = parse_front_matter(read_text(root, path))
            except ValueError as error:
                problems.append("%s: %s" % (path, error))
                continue
            found = (rule_problems(path, name, fields) or
                     body_problems(path, fields, body))
            if not found and fields["section"] not in keys:
                found = ["%s: section %s has no <!-- rules: %s --> slot in %s"
                         % (path, fields["section"], fields["section"],
                            template)]
            if not found:
                place = (fields["section"], int(fields["order"]))
                if place in placed:
                    found = ["%s: section %s order %s is also %s's" %
                             (path, place[0], place[1], placed[place])]
                else:
                    placed[place] = path
            problems += found
            if not found:
                rules.append(Rule(path, topic, name, fields, body))
    ids = {rule_id(rule) for rule in rules}
    problems += ["%s: exception_to %s is no rule" % (rule.path, one)
                 for rule in rules
                 for one in rule.fields.get("exception_to", [])
                 if one not in ids]
    return rules, (problems + index_problems(root, rules) +
                   slice_problems(root, rules))


def ordered(rules):
    return sorted(rules, key=lambda r: (int(r.fields["order"]), rule_id(r)))


def render_bullet(body):
    lines = body.rstrip("\n").split("\n")
    return "\n".join(["- " + lines[0]] +
                     [("  " + line) if line else line for line in lines[1:]])


def render_rules(rules):
    """The rules of one slot: bullets form a list, blocks are paragraphs."""
    out, previous = "", None
    for rule in ordered(rules):
        layout = rule.fields["layout"]
        text = (render_bullet(shown(rule)) if layout == "bullet"
                else shown(rule).rstrip("\n"))
        if previous is not None:
            out += "\n" if previous == layout == "bullet" else "\n\n"
        out += text
        previous = layout
    return out


def header(source):
    """The comment that opens a generated page, wrapped to 80 columns: where
    the page is generated from."""
    return textwrap.fill(
        "<!-- Generated by //tools:rules_gen from %s; do not edit. -->" %
        source, width=WIDTH, subsequent_indent="     ",
        break_long_words=False, break_on_hyphens=False)


def guide_page(root, topic, rules):
    template = read_text(root, "%s/%s/%s" % (RULES_DIR, topic, TEMPLATE_NAME))
    by_section = collections.defaultdict(list)
    for rule in rules:
        if rule.topic == topic:
            by_section[rule.fields["section"]].append(rule)
    lines = []
    for line in template.split("\n"):
        match = SLOT_RE.match(line)
        lines.append(render_rules(by_section[match.group(1)])
                     if match else line)
    return (header("%s/%s/ (prose in %s)" % (RULES_DIR, topic, TEMPLATE_NAME))
            + "\n\n" + "\n".join(lines))


def link(rule):
    """A Markdown link to a rule file; brackets in the title are escaped so
    that they do not end the link text."""
    text = title(rule).replace("[", "\\[").replace("]", "\\]")
    return "[%s](/%s)" % (text, rule.path)


def wrap_item(text):
    """A list item of `text`, wrapped to 80 columns; a code span stays on
    one line, and so does a link when it fits a line of its own."""
    def keep_whole(match):
        return match.group(0).replace(" ", UNBREAKABLE_SPACE)

    def keep_link(match):
        # A link wider than a line wraps in its label; its URL has no space.
        return keep_whole(match) if len(match.group(0)) + 2 <= WIDTH else (
            match.group(0))

    protected = LINK_RE.sub(keep_link, CODE_SPAN_RE.sub(keep_whole, text))
    return "\n".join(textwrap.wrap(
        "- " + protected, width=WIDTH, subsequent_indent="  ",
        break_long_words=False,
        break_on_hyphens=False)).replace(UNBREAKABLE_SPACE, " ")


def entry(rule):
    text = link(rule)
    if rule.fields["strength"] == "guidance":
        text += " (guidance)"
    return wrap_item(text)


def sectioned_list(root, rules):
    """Entries grouped under their section headings, in guide order."""
    headings = {}
    keys = []
    for topic in sorted({r.topic for r in rules}):
        topic_keys, _, topic_headings = template_slots(
            read_text(root, "%s/%s/%s" % (RULES_DIR, topic, TEMPLATE_NAME)))
        keys += [(topic, key) for key in topic_keys]
        headings.update({(topic, k): h for k, h in topic_headings.items()})
    groups = []
    for topic, key in keys:
        here = [r for r in rules
                if r.topic == topic and r.fields["section"] == key]
        if not here:
            continue
        heading = headings[(topic, key)]
        entries = [entry(rule) for rule in ordered(here)]
        if groups and groups[-1][:2] == (topic, heading):
            groups[-1][2].extend(entries)
        else:
            groups.append((topic, heading, entries))
    out = []
    for _, heading, entries in groups:
        out += ["## %s\n" % heading] + entries + [""]
    return "\n".join(out)


def authors_guide(root, rules):
    own = [r for r in rules
           if "author" in r.fields["audience"] and not checks(r)]
    return (header(ALL_RULES) + "\n\n# Authors' guide to the rules\n\n"
            "Every rule an author follows that no check enforces, by\n"
            "section of the guide. A check says what to do when its rule is "
            "broken; the\n"
            "rules that have one are in\n"
            "[the table of checked rules](/docs/rules/mechanized.md).\n\n" +
            sectioned_list(root, own))


def reviewer_index(root, audience, rules):
    own = [r for r in rules
           if audience in r.fields["audience"] and not checks(r)]
    body = sectioned_list(root, own) if own else (
        "Every rule of this kind has a check.\n")
    return (header(ALL_RULES) + "\n\n# Rules for %s review\n\n"
            "The rules of this kind that no check enforces, by section of\n"
            "the guide. A rule a check enforces is in\n"
            "[the table of checked rules](/docs/rules/mechanized.md).\n\n" %
            audience + body)


def mechanized_table(rules):
    rows = ["| %s | %s |" %
            (link(rule), ", ".join("`%s`" % c for c in checks(rule)))
            for rule in rules if checks(rule)]
    return (header(ALL_RULES) + "\n\n# Rules a check enforces\n\n"
            "| Rule | Check |\n|---|---|\n" + "\n".join(rows) + "\n")


def use_index(rules):
    """When each rule applies, for the rules that say so: what an agent reads
    to find the rules it needs."""
    items = sorted((r.fields["applies_when"].rstrip("."), link(r))
                   for r in rules if "applies_when" in r.fields)
    return (header(ALL_RULES) + "\n\n# When each rule applies\n\n"
            "Read the rules whose line fits what you are about to do. Only\n"
            "the rules that say when they apply are here.\n\n" +
            "\n".join(wrap_item("%s: %s" % item) for item in items) + "\n")


def derived_label(rule):
    """The link text of a rule in a topic index: its topic, and for a topic
    of numbered sections the section."""
    label = TOPIC_LABELS[rule.topic]
    if rule.topic in NUMBERED_TOPICS:
        label += " " + rule.fields["section"]
    return label


def index_link(rule, titled):
    """`[label](/path)` and the note after it. The label is the rule's
    `index_label`, else its title in a list (`titled`), else the topic's."""
    fields = rule.fields
    text = fields.get("index_label")
    if text is None:
        text = link(rule) if titled else "[%s](/%s)" % (
            derived_label(rule), rule.path)
    else:
        text = "[%s](/%s)" % (text, rule.path)
    return text + (" " + fields["index_note"] if "index_note" in fields
                   else "")


def index_line(lead, linked):
    """The lead's text, then the links of the rules of its line."""
    text = lead.fields["index_text"]
    titled = text.endswith(":")
    links = ", ".join(index_link(rule, titled) for rule in linked)
    return wrap_item("%s %s%s" % (text, links, "." if titled else ""))


def index_page(root, name, rules):
    """The topic index: a rule a check enforces is on no line of it, and a
    line all of whose rules have checks is left out."""
    own = [r for r in rules if r.fields.get("index") == name]
    followers = collections.defaultdict(list)
    for rule in own:
        if "index_with" in rule.fields:
            followers[rule.fields["index_with"]].append(rule)
    lines = []
    for lead in sorted((r for r in own if "index_text" in r.fields),
                       key=index_key):
        left = [r for r in [lead] + sorted(followers[lead.name], key=index_key)
                if not checks(r)]
        if left:
            lines.append(index_line(lead, left))
    template = read_text(root, INDEX_TEMPLATE % name)
    source = "%s/_index-%s.md and the rules' front matter" % (RULES_DIR, name)
    return (header(source) + "\n\n" +
            template.replace(INDEX_SLOT, "\n".join(lines)))


REPORT_FORMAT = """\
## Report

Answer with one line for each rule above, in this order, each rule once:

```text
RULE-ID pass|finding|n/a evidence
```

- `pass`: the change follows the rule; the evidence is the file:line you
  looked at.
- `finding`: the change breaks the rule; the evidence is
  the file:line, what is wrong and the fix.
- `n/a`: the rule does not apply to this change; the evidence says why.

Judge only what the change adds or changes. Text it does not touch, and a
line it only moves or renames, are out of scope, even where they break a
rule. Every finding blocks and carries its fix, with no grade.

A rule left out of the report is a refusal, not a pass.
"""


def slice_page(root, one, rules):
    members = sorted(
        (r for r in rules if one.name in r.fields.get("slice", [])),
        key=rule_id)
    out = [header("%s/_%s.md and the rules' front matter" %
                  (SLICES_DIR, one.name)),
           "# Slice: %s\n\n%s" % (one.name, one.body.rstrip("\n")),
           textwrap.fill("Applies to: " + ", ".join(
               "`%s`" % g for g in one.fields["applies_to"]) + ".",
               width=WIDTH, break_long_words=False, break_on_hyphens=False),
           "## Rules"]
    for rule in members:
        out.append("### %s (`%s`)\n\nFile: %s" %
                   (title(rule), rule_id(rule), rule.path))
        out.append(shown(rule).rstrip("\n"))
    out.append(REPORT_FORMAT.rstrip("\n"))
    return "\n\n".join(out) + "\n"


def generate(root):
    """{path: text} of every generated file for the rule files under root."""
    rules, _ = read_rules(root)
    if not rules:
        return {}
    out = {}
    for topic in sorted({r.topic for r in rules}):
        if GUIDES[topic]:
            out[GUIDES[topic]] = guide_page(root, topic, rules)
    out[AUTHORS_GUIDE] = authors_guide(root, rules)
    kinds = sorted({a for r in rules for a in r.fields["audience"]} -
                   set(NO_REVIEWER_INDEX))
    for kind in kinds:
        out[REVIEWER_INDEX % kind] = reviewer_index(root, kind, rules)
    out[MECHANIZED_TABLE] = mechanized_table(rules)
    if any("applies_when" in r.fields for r in rules):
        out[USE_INDEX] = use_index(rules)
    for name in index_templates(root):
        out[INDEX_PAGE % name] = index_page(root, name, rules)
    for name, one in read_slices(root)[0].items():
        out[SLICE_PAGE % name] = slice_page(root, one, rules)
    return out


def stale(root):
    """[(path, reason)] for each generated file that is not current."""
    expected = generate(root)
    found = []
    for path, text in sorted(expected.items()):
        full = os.path.join(root, path)
        if not os.path.isfile(full):
            found.append((path, "is missing"))
        elif read_text(root, path) != text:
            found.append((path, "is stale"))
    if USE_INDEX not in expected and os.path.isfile(
            os.path.join(root, USE_INDEX)):
        found.append((USE_INDEX, "is generated from no rule"))
    if expected:
        directory = os.path.join(root, RULES_DIR)
        for name in sorted(os.listdir(directory)):
            path = "%s/%s" % (RULES_DIR, name)
            if REVIEWER_RE.match(path) and path not in expected:
                found.append((path, "is generated from no rule"))
        base = os.path.join(root, SLICES_DIR)
        for name in sorted(os.listdir(base) if os.path.isdir(base) else ()):
            path = "%s/%s" % (SLICES_DIR, name)
            if name.endswith(".md") and not name.startswith("_") and (
                    path not in expected):
                found.append((path, "is generated from no template"))
    return found


def write(root, expected):
    for path, text in expected.items():
        full = os.path.join(root, path)
        os.makedirs(os.path.dirname(full), exist_ok=True)
        with open(full, "w", encoding="utf-8") as f:
            f.write(text)
    for path, reason in stale(root):
        if reason.startswith("is generated from no "):
            os.remove(os.path.join(root, path))


def main(argv):
    parser = argparse.ArgumentParser(prog="rules_gen", description=__doc__)
    parser.add_argument("--root", default=os.environ.get(
        "BUILD_WORKSPACE_DIRECTORY", os.getcwd()))
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--write", action="store_true",
                      help="rewrite the generated files")
    mode.add_argument("--check", action="store_true",
                      help="fail if a generated file is not current")
    args = parser.parse_args(argv)
    _, problems = read_rules(args.root)
    problems += read_slices(args.root)[1]
    for message in problems:
        print(message)
    if problems:
        return 1
    if args.write:
        write(args.root, generate(args.root))
        return 0
    behind = stale(args.root)
    for path, reason in behind:
        print("%s: %s; fix: %s" % (path, reason, WRITE_COMMAND))
    return 1 if behind else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
