# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Loads the rule files of docs/rules/ (step 25.27-exp, uses a and c).

A rule file is Markdown with a front-matter block; tools/rules_gen.py
documents the keys. Generated indexes and templates have no front matter
(or start with an underscore) and are not rules.
"""

import os
import re

import common

RULES_DIR = "docs/rules"


def parse(text):
    """Returns (front-matter dict, body) or None for a file without one."""
    if not text.startswith("---\n"):
        return None
    head, sep, body = text[4:].partition("\n---\n")
    if not sep:
        return None
    fields = {}
    for line in head.splitlines():
        key, colon, value = line.partition(": ")
        if colon:
            fields[key.strip()] = value.strip()
    return fields, body


def load():
    """Returns the rules as dicts: id (topic/name), topic, name, kind,
    section, title, body, text (title and body, what is searched)."""
    rules = []
    top = common.path_in_workspace(RULES_DIR)
    for root, _, names in sorted(os.walk(top)):
        for name in sorted(names):
            if not name.endswith(".md") or name.startswith("_"):
                continue
            path = os.path.join(root, name)
            parsed = parse(common.read_text(path))
            if parsed is None:
                continue
            fields, body = parsed
            topic = os.path.relpath(root, top)
            slug = name[:-3]
            title = fields.get("title", slug.replace("-", " "))
            rules.append({
                "id": "%s/%s" % (topic, slug), "topic": topic, "name": slug,
                "kind": fields.get("kind", ""),
                "section": fields.get("section", ""),
                "title": title, "body": body.strip(),
                "text": title + "\n" + body.strip(),
            })
    return rules


def sentences(text):
    """Splits Markdown prose into paragraphs, bullets and table rows no
    shorter than 4 words (the units use c compares)."""
    units = []
    for block in re.split(r"\n\s*\n", text):
        block = block.strip()
        if block.startswith("```"):
            continue
        # A list item is a unit of its own; a continuation line joins it.
        items = re.split(r"\n(?=\s*(?:[-*]|\d+\.)\s)", block)
        for item in items:
            flat = re.sub(r"\s+", " ", item).strip()
            if len(flat.split()) >= 4 and not flat.startswith("|---"):
                units.append(flat)
    return units
