# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Checks the citations of a research note.

A research note (docs/plan/notes/) cites a fetched URL or a repository
`path:symbol` (or, for an external source at an immutable pin, `path:line`)
for every claim. This tool checks the citations a program can
check, before a fact-checker of another model family reads the note
(docs/rules/process/research-notes-fact-checked.md):

  - each URL answers a fetch with a 2xx status;
  - an arXiv id whose title the note gives, in double quotes just before the
    id or its URL (`"Attention Is All You Need" arXiv:1706.03762`), has that
    title on its arxiv.org abstract page, whose <title> reads `[ID] Title`
    (the template of arXiv's browse application, browse/templates/abs/abs.html
    in https://github.com/arXiv/arxiv-browse, develop branch, fetched
    2026-10-24, has the title block
    `[{{ requested_id }}] {{ abs_meta.title|tex2utf }}`);
  - each number the note quotes appears on a page it cites. The unit is one
    item: a list item, a table row or a paragraph. A number counts when it
    has a decimal point, a `%`, or three or more digits; numbers inside URLs,
    repository citations, arXiv ids, version tags and dates do not, and
    neither does a year: four digits, 1900 to 2099, no comma, right after a
    preposition of time (in, since, until, till, before, after, during,
    from, circa), a month name, an opening bracket or `al.,` (so `in 2026`
    and `(2019)` are years, `1950 rows` and `2,000 samples` are quoted). An
    item with the word UNVERIFIED (the researcher's mark for a claim it
    could not verify) is not checked, and neither is a line that
    begins `COMPUTED:` after an optional list marker (a figure the note works
    out from figures it cites: the line shows the formula and its
    inputs, `COMPUTED: 34.8 / 10 = 3.48`, and the fact-checker recomputes it
    instead of looking for a page);
  - each repository `path:LINE` or `path:FIRST-LAST` names a tracked file
    with that line. The citation parsing is citation_screen's;
  - each repository `path:SYMBOL` (a function, class, test name or rule id; or
    for Markdown the heading's anchor, `docs/x.md:the-pre-merge-record`; an
    anchor that starts with digits reads as a line number, so cite such a
    section by another symbol)
    names a tracked file that holds the symbol as a whole word (a Markdown
    anchor: as the GitHub anchor of one of its headings). A line number names
    a place that moves with every edit and rebase, so a note cites our own
    repository by symbol (docs/rules/process/research-notes-fact-checked.md).

It prints one line per failed citation, `NOTE:LINE: what`, and exits 1 when
any fails, 2 on a usage error.

Fetched text is untrusted data. The only thing done with it is a string
comparison: it is never run, and no URL in it is followed; the tool fetches
the note's URLs and the abstract pages of the arXiv ids the note gives.

    python3 -I tools/agents/research_check.py NOTE [--repo DIR]
"""

import argparse
import html
import http.client
import os
import re
import subprocess
import sys
import urllib.error
import urllib.request

# python3 -I does not put the script's directory on sys.path.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import citation_screen  # noqa: E402

# A host-tool timeout (docs/style.md 1.11): a remote server cannot signal
# that it is stuck. It bounds each blocking socket operation, not the whole
# fetch (urlopen's timeout is "for blocking operations like the connection
# attempt", help(urllib.request.urlopen), and each read(n) restarts it), so a
# server that sends a byte every few seconds is bounded in bytes
# (MAX_PAGE_BYTES), not in time. Accepted: an attended tool, run on URLs the
# researcher already fetched. No retry: a timeout is a failed citation.
# Measured 2026-10-24 (README, "Measured"): the 133 URLs the notes cite
# answered in 1.5 s at most; 30 s is 20 times that.
FETCH_TIMEOUT_SECONDS = 30
# Measured 2026-10-24 (README, "Measured"): the largest page the notes cite
# is 707,147 bytes; 2,000,000 is 2.8 times that. A download (PDF, e-print) is
# cut, as only the status and a string search are used.
MAX_PAGE_BYTES = 2_000_000
USER_AGENT = "dcfs-research-check"

# A URL stops at white space, quotes and brackets, but keeps a parenthesis
# pair inside it (`wiki/Foo_(bar)`), so the `)` that closes a Markdown link
# or a parenthesis around the URL is not part of it; trailing marks are cut.
URL_RE = re.compile(
    r"https?://(?:[^\s<>\"'`\[\]()]|\([^\s<>\"'`\[\]()]*\))+")
URL_TRAILING = ".,;:!?"
ARXIV_ID = r"(?:\d{4}\.\d{4,5}|[a-z-]+(?:\.[A-Z]{2})?/\d{7})"
ARXIV_URL_RE = re.compile(
    r"https?://(?:www\.)?arxiv\.org/(?:abs|pdf|html|e-print)/(%s)(?:v\d+)?" %
    ARXIV_ID)
ARXIV_TEXT_RE = re.compile(r"arXiv:\s?(%s)(?:v\d+)?" % ARXIV_ID, re.I)
ARXIV_ABSTRACT = "https://arxiv.org/abs/%s"
# The quoted title just before a citation: only spaces, commas and opening
# brackets may stand between the closing quote and the citation.
TITLE_BEFORE_RE = re.compile(r"[\"“]([^\"“”]{3,}?)[\"”]"
                             r"[\s,(\[]*$")
PAGE_TITLE_RE = re.compile(
    r"<title>\s*\[[^\]]+\]\s*(.*?)\s*</title>", re.S | re.I)
DATE_RE = re.compile(r"\b\d{4}-\d{2}-\d{2}\b")
NUMBER_RE = re.compile(r"(?<![\w.])\d+(?:,\d+)*(?:\.\d+)?(?!\w)")
BLOCK_START_RE = re.compile(r"<(script|style)\b", re.I)
BLOCK_END_RES = {
    "script": re.compile(r"</script\s*>", re.I),
    "style": re.compile(r"</style\s*>", re.I),
}
# A tag stops at the next `<` too, so that a page of `<` with no `>` costs
# one pass, not one per `<`.
TAG_RE = re.compile(r"<[^<>]*>")
YEAR_BEFORE_RE = re.compile(
    r"(?:\b(?:in|since|until|till|before|after|during|from|circa|"
    r"jan(?:uary)?|feb(?:ruary)?|mar(?:ch)?|apr(?:il)?|may|june?|july?|"
    r"aug(?:ust)?|sep(?:t(?:ember)?)?|oct(?:ober)?|nov(?:ember)?|"
    r"dec(?:ember)?)\.?\s+|[(\[]\s*|\bal\.,\s*)$", re.I)
FENCE_RE = re.compile(r"^\s*(```|~~~)")
LIST_ITEM_RE = re.compile(r"^\s*(?:[-*+]|\d+[.)])\s")
TABLE_ROW_RE = re.compile(r"^\s*\|")
HEADING_RE = re.compile(r"^#{1,6}\s")
UNVERIFIED = "UNVERIFIED"
# Items wrap, so the skip is per physical line: only the COMPUTED: line is
# exempt (docs/rules/process/research-notes-fact-checked.md).
COMPUTED_LINE = re.compile(r"\s*(?:[-*+]|\d+[.)])?\s*COMPUTED:")


class FetchError(Exception):
    """A fetch that got no answer; the text says why."""


def http_fetch(url, urlopen=urllib.request.urlopen):
    """(status, text) of a GET; an error status is a result, no answer a
    FetchError. At most MAX_PAGE_BYTES of the body are read."""
    try:
        request = urllib.request.Request(
            url, headers={"User-Agent": USER_AGENT})
        with urlopen(request, timeout=FETCH_TIMEOUT_SECONDS) as reply:
            body = reply.read(MAX_PAGE_BYTES)
            return reply.status, body.decode("utf-8", errors="replace")
    except urllib.error.HTTPError as error:
        return error.code, ""
    except (OSError, ValueError, http.client.HTTPException) as error:
        reason = getattr(error, "reason", error)
        if isinstance(reason, TimeoutError):
            raise FetchError("timed out after %d s" % FETCH_TIMEOUT_SECONDS)
        raise FetchError(str(reason))


def chunks(text):
    """[(first line number, text)] of the items of a note: a list item, a
    table row, a heading or a paragraph. Fenced blocks are left out."""
    found = []
    current = None
    in_fence = False
    for number, line in enumerate(text.split("\n"), 1):
        if FENCE_RE.match(line):
            in_fence = not in_fence
            current = None
            continue
        if in_fence:
            continue
        if not line.strip():
            current = None
            continue
        if TABLE_ROW_RE.match(line) or HEADING_RE.match(line):
            found.append((number, [line]))
            current = None
            continue
        if current is None or LIST_ITEM_RE.match(line):
            current = (number, [])
            found.append(current)
        current[1].append(line)
    return [(first, "\n".join(lines)) for first, lines in found]


def urls_of(text):
    """[(url, offset)] of the URLs of a text."""
    return [(m.group(0).rstrip(URL_TRAILING), m.start())
            for m in URL_RE.finditer(text)]


def arxiv_titles(text):
    """[(id, title or None, offset)] of the arXiv ids of an item: the id of
    an arxiv.org URL or of `arXiv:ID`, with the quoted title before it."""
    refs = [(m.group(1), m.start()) for m in ARXIV_URL_RE.finditer(text)]
    refs += [(m.group(1), m.start()) for m in ARXIV_TEXT_RE.finditer(text)]
    found = []
    for arxiv_id, offset in sorted(refs, key=lambda ref: ref[1]):
        before = TITLE_BEFORE_RE.search(text[:offset])
        found.append((arxiv_id, before.group(1) if before else None, offset))
    return found


def is_year(digits, before):
    """Whether four digits written without a comma, after the text `before`,
    read as a year: see the module doc."""
    return (len(digits) == 4 and 1900 <= int(digits) <= 2099
            and YEAR_BEFORE_RE.search(before) is not None)


def mask(text, patterns):
    """The text with each match of the patterns blanked, offsets kept."""
    for pattern in patterns:
        text = pattern.sub(lambda m: " " * len(m.group(0)), text)
    return text


def quoted_numbers(text):
    """[(number as digits, offset)] the item quotes: see the module doc."""
    masked = mask(text, (URL_RE, citation_screen.PATH_LINE, SYMBOL_CITE,
                         ARXIV_TEXT_RE, citation_screen.VERSION, DATE_RE))
    found = []
    for match in NUMBER_RE.finditer(masked):
        written = match.group(0)
        digits = written.replace(",", "")
        percent = masked[match.end():match.end() + 1] == "%"
        whole = "." not in digits
        year = (whole and "," not in written
                and is_year(digits, masked[:match.start()]))
        if not whole or percent or (len(digits) >= 3 and not year):
            found.append((digits, match.start()))
    return found


def strip_blocks(page):
    """The page with each <script> and <style> element, up to its end tag,
    replaced by a space. An element with no end tag is left as it is. One
    pass: a regular expression with `.*?` to the end tag, tried at every
    unclosed start tag, is quadratic on a page of unclosed tags."""
    parts = []
    pos = 0
    unclosed = set()
    while True:
        start = BLOCK_START_RE.search(page, pos)
        if start is None:
            break
        name = start.group(1).lower()
        end = None if name in unclosed else BLOCK_END_RES[name].search(
            page, start.end())
        if end is None:
            unclosed.add(name)
            parts.append(page[pos:start.end()])
            pos = start.end()
        else:
            parts.append(page[pos:start.start()] + " ")
            pos = end.end()
    parts.append(page[pos:])
    return "".join(parts)


def page_text(page):
    """The visible text of a page, for a string search: no scripts, styles
    or tags, entities decoded, thousands separators dropped."""
    text = html.unescape(TAG_RE.sub(" ", strip_blocks(page)))
    return re.sub(r"(?<=\d),(?=\d{3})", "", text)


def on_page(number, text):
    return re.search(r"(?<![\w.])%s(?!\d|\.\d)" % re.escape(number),
                     text) is not None


def normal_title(title):
    return " ".join(html.unescape(title).split()).casefold()


class Pages:
    """Each URL fetched once: its text, or why it failed."""

    def __init__(self, fetch):
        self.fetch = fetch
        self.results = {}

    def get(self, url):
        """(text, None) or (None, why)."""
        if url not in self.results:
            try:
                status, text = self.fetch(url)
            except FetchError as error:
                self.results[url] = (None, str(error))
            else:
                self.results[url] = (
                    (text, None) if 200 <= status < 300
                    else (None, "answered %d" % status))
        return self.results[url]


def repo_citation_problem(cite, root, tracked):
    """Why a repository citation fails, or None."""
    source, first, last, _ = cite
    where = "%s:%d" % (source, first) + (
        "-%d" % last if last != first else "")
    if source not in tracked or not os.path.isfile(
            os.path.join(root, source)):
        return "%s: not a tracked file of the repository" % where
    if first < 1 or last < first:
        return "%s is not a line range" % where
    with open(os.path.join(root, source), encoding="utf-8",
              errors="replace") as f:
        count = len(citation_screen.file_lines(f.read()))
    if last > count:
        return "%s is past the end of the file (%d lines)" % (where, count)
    return None


# A repository citation by symbol: a path under a top-level directory of this
# repository, a colon, then a name that starts with a letter or an underscore
# (a number would be a line, which citation_screen parses) and may hold `::`,
# `.`, `-`, `~` and `#`.
SYMBOL_CITE = re.compile(
    r"(?<![\w/.+-])((?:[A-Za-z0-9_.+-]+/)+[A-Za-z0-9_.+-]+"
    r"\.[A-Za-z][A-Za-z0-9]*):(~?[A-Za-z_][\w:.~#-]*)")


def repo_symbol_citations(text):
    """[(source, symbol, offset)] of the `path:symbol` citations of a repository
    path in text. A trailing period, colon or hyphen after the name is the
    sentence's, not the symbol's."""
    found = []
    for match in SYMBOL_CITE.finditer(text):
        if not citation_screen.is_repo_source(match.group(1)):
            continue
        found.append((match.group(1), match.group(2).rstrip(".:-"),
                      match.start()))
    return found


def heading_anchors(text):
    """The GitHub anchors of the headings of a Markdown text: lowercase, the
    punctuation dropped, spaces as hyphens, a repeated heading's later
    anchors suffixed -1, -2, ...; a heading inside a code fence is none, and
    closing # marks are not part of the title."""
    anchors = set()
    seen = {}
    fenced = False
    for line in text.split("\n"):
        if FENCE_RE.match(line):
            fenced = not fenced
        elif not fenced and HEADING_RE.match(line):
            title = re.sub(r"\s+#+\s*$", "", line.strip()).lstrip("#")
            title = title.strip().lower()
            slug = re.sub(r"[^\w\- ]", "", title).replace(" ", "-")
            count = seen.get(slug, 0)
            seen[slug] = count + 1
            anchors.add(slug if count == 0 else "%s-%d" % (slug, count))
    return anchors


def repo_symbol_problem(source, symbol, root, tracked):
    """Why a repository symbol citation fails, or None."""
    where = "%s:%s" % (source, symbol)
    if source not in tracked or not os.path.isfile(
            os.path.join(root, source)):
        return "%s: not a tracked file of the repository" % where
    with open(os.path.join(root, source), encoding="utf-8",
              errors="replace") as f:
        text = f.read()
    if source.endswith(".md") and "-" in symbol:
        # A hyphenated name in Markdown is a heading's anchor; the hyphenated
        # words of the body are no citation target.
        if symbol in heading_anchors(text):
            return None
    elif re.search(r"(?<![\w-])%s(?![\w-])" % re.escape(symbol), text):
        return None
    elif source.endswith(".md") and symbol in heading_anchors(text):
        return None
    return "%s: %s is not in %s" % (where, symbol, source)


def line_of(first, item, offset):
    """The line number of an offset in an item that starts at line first."""
    return first + item.count("\n", 0, offset)


def arxiv_problems(first, item, pages):
    """[(line, what)] of the arXiv titles of an item that do not hold."""
    found = []
    for arxiv_id, title, offset in arxiv_titles(item):
        if title is None:
            continue
        line = line_of(first, item, offset)
        url = ARXIV_ABSTRACT % arxiv_id
        body, why = pages.get(url)
        if body is None:
            found.append((line, "%s: %s" % (url, why), url))
            continue
        shown = PAGE_TITLE_RE.search(body)
        if shown is None:
            found.append((line, "arXiv:%s: %s has no title of the form "
                          "`[ID] Title`" % (arxiv_id, url), None))
        elif normal_title(shown.group(1)) != normal_title(title):
            found.append((line, "arXiv:%s is titled %r on %s, not %r" % (
                arxiv_id, " ".join(shown.group(1).split()), url, title),
                None))
    return found


def item_line(item, offset):
    start = item.rfind("\n", 0, offset) + 1
    end = item.find("\n", offset)
    return item[start:end if end >= 0 else len(item)]


def number_problems(first, item, good):
    """[(line, what, key)] of the quoted numbers of an item that are on none
    of the pages it cites (good: [(url, body)])."""
    texts = [page_text(body) for _, body in good]
    return [(line_of(first, item, offset),
             "number %s is on none of the pages this item cites (%s)" % (
                 digits, ", ".join(url for url, _ in good)),
             (first, digits))
            for digits, offset in quoted_numbers(item)
            if not COMPUTED_LINE.match(item_line(item, offset))
            if not any(on_page(digits, text) for text in texts)]


def check_note(text, fetch, root, tracked, name):
    """[problem line] of a note, in line order."""
    pages = Pages(fetch)
    problems = []
    reported = set()

    def add(line, what, key=None):
        """Add a problem; one with a key is added once."""
        if key is not None:
            if key in reported:
                return
            reported.add(key)
        problems.append((line, "%s:%d: %s" % (name, line, what)))

    for first, item in chunks(text):
        good = []
        for url, offset in urls_of(item):
            body, why = pages.get(url)
            if body is None:
                add(line_of(first, item, offset), "%s: %s" % (url, why), url)
            else:
                good.append((url, body))
        for found in arxiv_problems(first, item, pages):
            add(*found)
        if good and UNVERIFIED not in item:
            for found in number_problems(first, item, good):
                add(*found)
        masked = mask(item, (URL_RE,))
        for cite in citation_screen.repo_citations(masked):
            why = repo_citation_problem(cite, root, tracked)
            if why is not None:
                add(line_of(first, item, cite[3]), why)
        for source, symbol, offset in repo_symbol_citations(masked):
            why = repo_symbol_problem(source, symbol, root, tracked)
            if why is not None:
                add(line_of(first, item, offset), why)
    return [line for _, line in sorted(problems, key=lambda p: p[0])]


def tracked_files(root):
    listed = subprocess.run(
        ["git", "-C", root, "ls-files", "-z"], capture_output=True,
        check=True)
    return set(listed.stdout.decode("utf-8", "replace").split("\0"))


def main(argv, stdout=None, stderr=None, fetch=http_fetch, tracked=None):
    stdout = stdout or sys.stdout
    stderr = stderr or sys.stderr
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("note")
    parser.add_argument("--repo", default=os.getcwd(),
                        help="the checkout (default: the current directory)")
    args = parser.parse_args(argv)
    try:
        with open(args.note, encoding="utf-8") as f:
            text = f.read()
        if tracked is None:
            tracked = tracked_files(args.repo)
    except (OSError, subprocess.CalledProcessError) as error:
        stderr.write("%s\n" % error)
        return 2
    problems = check_note(text, fetch, args.repo, tracked, args.note)
    for line in problems:
        stdout.write(line + "\n")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
