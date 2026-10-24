# SPDX-License-Identifier: MIT
"""Reads the pinned Google style guides by section.

The pinned copy is the google/styleguide archive Bazel fetches
(third_party/google_styleguide): cppguide.html, pyguide.md and
shellguide.md. A section is addressed `<guide>#<anchor>`, the anchor being
the one the live guide links to:

- cpp: the `id` of an `<h2>` or `<h3>`;
- python and shell: the numbered one (`s2.1-lint`, else the first) of the
  `<a id="...">` lines above a heading, for a heading of level 2 or deeper.
  The Definition, Pros, Cons and Decision headings are parts of a section,
  not sections.

Nothing of a guide is copied: `sections` lists anchors and titles, and
`section_text` returns the text of one section from the pinned copy.
"""

import collections
import glob
import html
import os
import re

Section = collections.namedtuple("Section", "anchor title level")

# guide -> (file in the archive, name, page of the live guide)
GUIDES = {
    "cpp": ("cppguide.html", "Google C++ Style Guide", "cppguide.html"),
    "python": ("pyguide.md", "Google Python Style Guide", "pyguide.html"),
    "shell": ("shellguide.md", "Google Shell Style Guide", "shellguide.html"),
}
LIVE_URL = "https://google.github.io/styleguide/"

HTML_HEADING = re.compile(r"<h([1-6])\b([^>]*)>(.*?)</h\1>", re.S)
HTML_ID = re.compile(r'\bid="([^"]+)"')
HTML_TAG = re.compile(r"<[^>]*>")
MD_HEADING = re.compile(r"^(#{1,6}) +(.+?) *$")
MD_ANCHOR = re.compile(r'^<a id="([^"]+)"></a>$')
MD_NUMBERED_ANCHOR = re.compile(r"^s\d")
MD_NUMBER = re.compile(r"^[\d.]+ +")
MD_LINK = re.compile(r"\[([^\]]*)\]\([^)]*\)")
MD_ESCAPE = re.compile(r"\\(.)")
PART_TITLES = frozenset({"Definition", "Pros", "Cons", "Decision"})
HTML_LEVELS = (2, 3)


def find_pinned(root):
    """The directory Bazel fetched the archive to, or None if it is not
    fetched: the external directory of the output base that the
    bazel-<workspace> symlink of `root` points into (the execroot's own
    external directory holds only what the last build used)."""
    for link in sorted(glob.glob(os.path.join(root, "bazel-*"))):
        execroot = os.path.realpath(link)
        base = os.path.dirname(os.path.dirname(execroot))
        if os.path.basename(os.path.dirname(execroot)) != "execroot":
            continue
        found = sorted(glob.glob(os.path.join(base, "external",
                                              "*google_styleguide")))
        if found:
            return found[0]
    return None


def read_guide(pinned, guide):
    with open(os.path.join(pinned, GUIDES[guide][0]), encoding="utf-8") as f:
        return f.read()


def html_headings(text):
    """[(level, id or None, title, start, end)] of every heading, where
    `end` is the start of the next heading of the same or a higher level."""
    found = [(int(m.group(1)), HTML_ID.search(m.group(2)),
              " ".join(html.unescape(HTML_TAG.sub("", m.group(3))).split()),
              m.start()) for m in HTML_HEADING.finditer(text)]
    out = []
    for i, (level, anchor, title, start) in enumerate(found):
        end = next((s for lv, _, _, s in found[i + 1:] if lv <= level),
                   len(text))
        out.append((level, anchor.group(1) if anchor else None, title, start,
                    end))
    return out


def md_headings(lines):
    """[(level, anchor or None, title, first, start, end)] of every heading
    outside code fences: `first` is the line of the anchors above it,
    `start` its own line, and `end` the first line of what follows the
    section (the anchors above the next heading of the same or a higher
    level)."""
    found = []
    anchors, first, fenced = [], 0, False
    for i, line in enumerate(lines):
        if line.lstrip().startswith("```"):
            fenced, anchors = not fenced, []
            continue
        if fenced:
            continue
        heading = MD_HEADING.match(line)
        anchor = MD_ANCHOR.match(line)
        if heading:
            found.append((len(heading.group(1)),
                          primary_anchor(anchors),
                          plain_title(heading.group(2)),
                          first if anchors else i, i))
            anchors = []
        elif anchor:
            first = i if not anchors else first
            anchors.append(anchor.group(1))
        elif line.strip():
            anchors = []
    out = []
    for i, (level, anchor, title, first, start) in enumerate(found):
        end = next((f for lv, _, _, f, _ in found[i + 1:] if lv <= level),
                   len(lines))
        out.append((level, anchor, title, first, start, end))
    return out


def primary_anchor(anchors):
    numbered = [a for a in anchors if MD_NUMBERED_ANCHOR.match(a)]
    return (numbered or anchors or [None])[0]


def plain_title(title):
    """A Markdown heading's text as plain ASCII text: no link, escape or
    code span."""
    title = MD_ESCAPE.sub(r"\1", MD_LINK.sub(r"\1", title))
    return title.replace("`", "").replace("\u2026", "...")


def is_part(level, title):
    """Whether a heading is a Definition, Pros, Cons or Decision of the
    section above it: "2.1.1 Definition", or "Arrays Pros" in the Shell
    guide."""
    words = MD_NUMBER.sub("", title).split()
    return level >= 4 and bool(words) and words[-1] in PART_TITLES


def sections(pinned, guide):
    """[Section] of the guide, in document order; KeyError for a guide that
    is not pinned."""
    if guide not in GUIDES:
        raise KeyError(guide)
    text = read_guide(pinned, guide)
    if guide == "cpp":
        return [Section(anchor, title, level)
                for level, anchor, title, _, _ in html_headings(text)
                if anchor and level in HTML_LEVELS]
    return [Section(anchor, title, level)
            for level, anchor, title, _, _, _ in md_headings(text.split("\n"))
            if anchor and level >= 2 and not is_part(level, title)]


def section_text(pinned, guide, anchor, to_markdown):
    """The text of one section, subsections included, from the pinned copy.
    `to_markdown` turns the HTML of the C++ guide's section into Markdown.
    KeyError(anchor) if the guide has no such section."""
    text = read_guide(pinned, guide)
    if guide == "cpp":
        for _, found, _, start, end in html_headings(text):
            if found == anchor:
                return to_markdown(text[start:end])
    else:
        lines = text.split("\n")
        for _, found, _, _, start, end in md_headings(lines):
            if found == anchor:
                return "\n".join(lines[start:end]).rstrip("\n") + "\n"
    raise KeyError(anchor)
