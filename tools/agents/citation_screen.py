# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Screens cited lines against their comments (plan step 25.106).

25.45's checker shows that a cited kernel line exists, not that it says what
the comment claims. This script finds the comments that cite a source with a
location, fetches the cited lines from sources available offline, and asks
the first available model of the dcfs-reviewer chain one closed question per
citation: do these lines support the claim? Every answer other than
`supports` goes to the same model to confirm or reject. Totoro (the local 9B
model) screens first only with `--model totoro/qwen3.5-9b`: on the measured
set it hid a wrong citation and spared the stronger model 6 of 38 pairs
(docs/plan/notes/citation-screen-2026-10-24.md, "Recommendation").

Citation forms (a comment is a `//` or `#` block, joined into one line):
  - kernel `path:LINE` or `path:FIRST-LAST` with a version tag such as
    v7.3-rc7 in the same block (the nearest tag is the citation's), read with
    `git show TAG:path` from a kernel git tree, or from a plain source tree
    for its one pinned version;
  - repository `path:LINE` of a tracked top-level directory, read from the
    checkout;
  - man page `name(N) HEADING` or `name(N), section "Heading"`, read from the
    installed pages.
What cannot be fetched is skipped and counted by reason.

Commands: `pairs` lists the pairs (JSONL) and the skip counts, `screen` asks
the models, `seed` makes wrong citations from right labelled ones, `score`
counts hits, misses and false alarms of labelled results.
Model calls run `opencode run --agent closed-book` from /tmp/opencode/cli
(OPENCODE.local.md, "CLI runs"); they do not run in Bazel.
"""

import argparse
import collections
import dataclasses
import glob
import gzip
import json
import os
import re
import shlex
import subprocess
import sys
import urllib.request

# How much source a prompt shows around the cited lines. Chosen, not tuned:
# the measurement (docs/plan/notes/citation-screen-2026-10-24.md) used these,
# and a window that holds the true line of a citation a few lines off hides
# that error (the note's "What the misses were").
WINDOW_BEFORE = 3
WINDOW_AFTER = 8
MAX_LINES = 40
# About 2,000 tokens of a man page section, a size the 98K-token context of
# totoro (OPENCODE.local.md, "Totoro") holds many times over.
MAX_MAN_LINES = 120
# OPENCODE.local.md, "Totoro": a 10-minute limit per prompt.
MODEL_TIMEOUT_SECONDS = 600
INTERRUPT_TIMEOUT_SECONDS = 60
# OPENCODE.local.md, "CLI runs": every CLI run starts here, so it adds no
# project to the UI.
CLI_DIRECTORY = "/tmp/opencode/cli"
OPENCODE_CONFIG = os.path.expanduser("~/.config/opencode/opencode.json")
# Two lines: a verdict and one line of reason.
MAX_ANSWER_TOKENS = 300

VERDICTS = ("supports", "does not", "cannot tell")
CONFIRMATIONS = ("confirmed", "rejected")

# The top-level directories of this repository; a path under one is a
# repository citation, any other directory path with a version is the kernel.
REPO_DIRS = frozenset((
    "dcfs", "tools", "test", "docs", "bench", "formal", "third_party", "man",
    ".github", ".claude"))
SLASH_COMMENT_EXTENSIONS = (".cc", ".h", ".c", ".cpp", ".proto")
HASH_COMMENT_EXTENSIONS = (".py", ".sh", ".bazel", ".bzl")

PATH_LINE = re.compile(
    r"(?<![\w/.+-])((?:[A-Za-z0-9_.+-]+/)+[A-Za-z0-9_.+-]+"
    r"\.[A-Za-z][A-Za-z0-9]*):(\d+)(?:-(\d+))?")
# A version may end a sentence (`v7.3-rc7.)`), so a period not followed by a
# digit may follow it; a `-` or a word character may not, or the optional
# parts would backtrack to a shorter version.
VERSION = re.compile(
    r"(?<![\w.])v\d+\.\d+(?:\.\d+)?(?:-rc\d+)?(?![\w-]|\.\d)")
MAN_HEADINGS = (
    "NAME|SYNOPSIS|DESCRIPTION|OPTIONS|RETURN VALUE|EXIT STATUS|ERRORS|"
    "ENVIRONMENT|FILES|VERSIONS|STANDARDS|HISTORY|NOTES|CAVEATS|BUGS|"
    "EXAMPLES|SEE ALSO|CONFORMING TO|ATTRIBUTES")
MAN_CITATION = re.compile(
    r"\b([a-z_][a-z0-9_.-]*\([1-9]\))[,:]?\s+(?:section\s+|§\s*)?"
    r'(?:"([^"]+)"|“([^”]+)”|(' + MAN_HEADINGS + r")\b)")
SENTENCE_END = re.compile(r"(?<=[.;:?!])\s+(?=[A-Z(])")
SLASH_COMMENT = re.compile(r"^\s*//+\s?(.*)$")
HASH_COMMENT = re.compile(r"^\s*#(?!!)\s?(.*)$")

SKIP_UNPINNED = "unpinned kernel citation"


class ModelError(Exception):
    """A model call failed or timed out; the text says why."""


@dataclasses.dataclass(frozen=True)
class Citation:
    kind: str
    source: str
    version: str
    first: int
    last: int
    heading: str
    claim: str
    origin: str


@dataclasses.dataclass(frozen=True)
class Pair:
    origin: str
    kind: str
    source: str
    version: str
    first: int
    last: int
    heading: str
    claim: str
    lines: str
    label: str = None


def comment_blocks(path, text):
    """[(first line number, text)] of the comment blocks of a file.

    A block is consecutive lines that are only a comment; a trailing comment
    after code starts no block. Other file types have no blocks.
    """
    if path.endswith(SLASH_COMMENT_EXTENSIONS):
        pattern = SLASH_COMMENT
    elif path.endswith(HASH_COMMENT_EXTENSIONS):
        pattern = HASH_COMMENT
    else:
        return []
    blocks = []
    current = None
    for number, line in enumerate(text.split("\n"), 1):
        match = pattern.match(line)
        if not match:
            current = None
            continue
        if current is None:
            current = (number, [])
            blocks.append(current)
        current[1].append(match.group(1).strip())
    return [(number, " ".join(part for part in parts if part))
            for number, parts in blocks]


def sentence_spans(text):
    spans = []
    start = 0
    for match in SENTENCE_END.finditer(text):
        spans.append((start, match.start()))
        start = match.end()
    spans.append((start, len(text)))
    return spans


def claim_around(text, position):
    """The sentence holding `position` and the one before it."""
    spans = sentence_spans(text)
    index = next(i for i, (start, end) in enumerate(spans)
                 if start <= position <= end)
    return text[spans[max(0, index - 1)][0]:spans[index][1]]


def nearest_version(text, span):
    """The version tag nearest the citation; a tie goes to the later one."""
    best = None
    for match in VERSION.finditer(text):
        gap = max(span[0] - match.end(), match.start() - span[1], 0)
        if best is None or gap <= best[0]:
            best = (gap, match.group(0))
    return best[1] if best else None


def path_line_parts(match):
    """(source, first, last) of a PATH_LINE match."""
    first = int(match.group(2))
    return match.group(1), first, int(match.group(3) or first)


def is_repo_source(source):
    return source.split("/")[0] in REPO_DIRS


def repo_citations(text):
    """[(source, first, last, offset)] of the repository citations in free
    text, in order: a `path:LINE` or `path:FIRST-LAST` under a top-level
    directory of this repository."""
    return [path_line_parts(match) + (match.start(),)
            for match in PATH_LINE.finditer(text)
            if is_repo_source(match.group(1))]


def find_citations(path, text):
    """([Citation], Counter of skipped reasons) of one file's comments."""
    cites = []
    skipped = collections.Counter()
    for number, block in comment_blocks(path, text):
        origin = "%s:%d" % (path, number)
        for match in PATH_LINE.finditer(block):
            source, first, last = path_line_parts(match)
            claim = claim_around(block, match.start())
            if is_repo_source(source):
                cites.append(Citation("repo", source, None, first, last,
                                      None, claim, origin))
                continue
            version = nearest_version(block, match.span())
            if version is None:
                skipped[SKIP_UNPINNED] += 1
                continue
            cites.append(Citation("kernel", source, version, first, last,
                                  None, claim, origin))
        for match in MAN_CITATION.finditer(block):
            heading = match.group(2) or match.group(3) or match.group(4)
            cites.append(Citation("man", match.group(1), None, None, None,
                                  heading, claim_around(block, match.start()),
                                  origin))
    return cites, skipped


def file_lines(text):
    """The lines of a file; only \\n ends one (a form feed does not)."""
    lines = text.split("\n")
    return lines[:-1] if text.endswith("\n") else lines


def number_window(lines, first, last):
    """The numbered window around lines first..last, or None past the end."""
    if first > len(lines):
        return None
    low = max(1, first - WINDOW_BEFORE)
    high = min(len(lines), last + WINDOW_AFTER, low + MAX_LINES - 1)
    return "\n".join("%d| %s" % (n, lines[n - 1])
                     for n in range(low, high + 1))


ROFF_ESCAPES = (
    (re.compile(r"\\f(?:\[[^\]]*\]|\(..|.)"), ""),
    (re.compile(r"\\\(aq"), "'"),
    (re.compile(r"\\\(bu"), "*"),
    (re.compile(r"\\\((?:em|en)"), "-"),
    (re.compile(r"\\\((?:lq|rq|dq)"), '"'),
    (re.compile(r"\\[&|^]"), ""),
    (re.compile(r"\\-"), "-"),
    (re.compile(r"\\e"), "\\\\"),
)
# Macros whose arguments are the text; the alternating ones set their
# arguments together, the others space them.
TEXT_MACROS = {"B": " ", "I": " ", "BR": "", "RB": "", "BI": "", "IB": "",
               "IR": "", "RI": ""}


def roff_text(lines):
    """Plain text of roff lines: macros dropped, text macros kept."""
    out = []
    for line in lines:
        if line.startswith('.\\"') or line.startswith('\\"'):
            continue
        if line.startswith((".", "'")):
            parts = line[1:].split(None, 1)
            macro = parts[0] if parts else ""
            if macro not in TEXT_MACROS or len(parts) < 2:
                continue
            try:
                args = shlex.split(parts[1])
            except ValueError:
                args = parts[1].split()
            line = TEXT_MACROS[macro].join(args)
        for pattern, replacement in ROFF_ESCAPES:
            line = pattern.sub(replacement, line)
        out.append(line)
    return out


def man_section(page, heading):
    """The text of section `heading` of a man page's roff, or None."""
    lines = page.split("\n")
    wanted = heading.upper()
    body = None
    for line in lines:
        macro = re.match(r"^\.(SH|SS)\s+(.*)$", line)
        if macro:
            if body is not None and (macro.group(1) == "SH" or
                                     body[0] == "SS"):
                break
            title = macro.group(2).strip().strip('"').upper()
            if body is None and title == wanted:
                body = [macro.group(1)]
            continue
        if body is not None:
            body.append(line)
    if body is None:
        return None
    return "\n".join(roff_text(body[1:]))


class Sources:
    """The offline sources a citation is read from."""

    def __init__(self, kernel_tree, kernel_version, repo_root, man_dir):
        self.kernel_tree = kernel_tree
        self.kernel_version = kernel_version
        self.repo_root = repo_root
        self.man_dir = man_dir

    def fetch(self, cite):
        """(numbered text, None), or (None, why it cannot be fetched)."""
        if cite.kind == "man":
            return self.fetch_man(cite)
        if cite.kind == "repo":
            path = os.path.join(self.repo_root, cite.source)
            if not os.path.isfile(path):
                return None, "file not in the repository"
            with open(path, encoding="utf-8", errors="replace") as f:
                text = f.read()
        else:
            text, why = self.kernel_text(cite)
            if text is None:
                return None, why
        window = number_window(file_lines(text), cite.first, cite.last)
        if window is None:
            return None, "line beyond the end of the file"
        return window, None

    def kernel_text(self, cite):
        if self.kernel_tree is None:
            return None, "no kernel tree given"
        if os.path.exists(os.path.join(self.kernel_tree, ".git")):
            tag = subprocess.run(
                ["git", "-C", self.kernel_tree, "rev-parse", "-q",
                 "--verify", cite.version + "^{commit}"],
                capture_output=True, text=True)
            if tag.returncode != 0:
                return None, "kernel version not available"
            shown = subprocess.run(
                ["git", "-C", self.kernel_tree, "show",
                 "%s:%s" % (cite.version, cite.source)],
                capture_output=True, text=True, errors="replace")
            if shown.returncode != 0:
                return None, "file not in the kernel tree"
            return shown.stdout, None
        if cite.version != self.kernel_version:
            return None, "kernel version not available"
        path = os.path.join(self.kernel_tree, cite.source)
        if not os.path.isfile(path):
            return None, "file not in the kernel tree"
        with open(path, encoding="utf-8", errors="replace") as f:
            return f.read(), None

    def fetch_man(self, cite):
        name, section = re.match(r"(.*)\((\d)\)$", cite.source).groups()
        pages = sorted(glob.glob(os.path.join(
            self.man_dir, "man%s" % section, "%s.%s*" % (name, section))))
        if not pages:
            return None, "man page not installed"
        opener = gzip.open if pages[0].endswith(".gz") else open
        with opener(pages[0], "rt", encoding="utf-8", errors="replace") as f:
            page = f.read()
        body = man_section(page, cite.heading)
        if not body:
            return None, "man page section not found"
        lines = body.split("\n")
        if len(lines) > MAX_MAN_LINES:
            lines = lines[:MAX_MAN_LINES] + ["[truncated]"]
        return "\n".join(lines), None


def location(pair):
    """How the prompts name the cited place."""
    if pair.kind == "man":
        return "%s, section %s" % (pair.source, pair.heading)
    lines = ("%d" % pair.first if pair.first == pair.last
             else "%d-%d" % (pair.first, pair.last))
    where = "%s:%s" % (pair.source, lines)
    return "%s (Linux %s)" % (where, pair.version) if pair.version else where


def cited_block(pair):
    return (
        "COMMENT, which makes the claim:\n%s\n\n"
        "CITATION: %s\n"
        "CITED TEXT (numbered lines of the source; the citation names the "
        "lines given, the rest is context):\n%s\n" % (
            pair.claim, location(pair), pair.lines))


def screen_prompt(pair):
    return (
        "You check one citation in a source-code comment. Use only the text "
        "below; you cannot look anything up.\n\n"
        + cited_block(pair) + "\n"
        "Question: do the cited lines support what the comment claims about "
        "them?\n"
        "Answer in exactly two lines and nothing else.\n"
        "Line 1 is one of: supports | does not | cannot tell.\n"
        "Line 2 is one line of reason.\n"
        "Answer `supports` only when the text shows what the claim says. "
        "Answer `does not` when the text shows something else at the cited "
        "lines or contradicts the claim. Answer `cannot tell` when the text "
        "shown is not enough to decide.\n"
        "/no_think\n")


def confirm_prompt(pair, verdict, reason):
    return (
        "A small model checked one citation in a source-code comment and "
        "doubted it. Decide whether the doubt is right, from the text below "
        "only.\n\n"
        + cited_block(pair) + "\n"
        "The small model answered `%s`: %s\n\n"
        "Answer `confirmed` if the cited lines do not support the claim (the "
        "claim is wrong, or the citation points at other lines). Answer "
        "`rejected` if the cited lines do support the claim.\n"
        "Answer in exactly two lines and nothing else: line 1 is "
        "`confirmed` or `rejected`, line 2 is one line of reason.\n"
        % (verdict, reason))


def two_lines(text):
    """(first line, second line) of an answer of exactly two lines, or None.

    Blank lines are not lines; case is ignored in the first.
    """
    lines = [line.strip() for line in text.splitlines() if line.strip()]
    if len(lines) != 2:
        return None
    return lines[0].lower(), lines[1]


def unparsed(text):
    return "unparsed answer: %r" % text.strip()[:80]


def parse_verdict(text):
    """(verdict, reason); anything but the strict form is `cannot tell`."""
    parts = two_lines(text)
    if parts is None or parts[0] not in VERDICTS:
        return "cannot tell", unparsed(text)
    return parts


def parse_confirmation(text):
    parts = two_lines(text)
    if parts is None or parts[0] not in CONFIRMATIONS:
        return "unclear", unparsed(text)
    return parts


def opencode_events(stdout):
    """The JSON events of `opencode run --format json`; other lines drop."""
    events = []
    for line in stdout.splitlines():
        try:
            event = json.loads(line)
        except ValueError:
            continue
        if isinstance(event, dict):
            events.append(event)
    return events


def interrupt_session(partial_stdout, env):
    """Stops the session of a timed-out run; says what it did, for the log.

    `opencode run` is a client of a background service: killing it leaves the
    session generating, and totoro has one slot, so the next call would queue
    behind a runaway answer.
    """
    if isinstance(partial_stdout, bytes):
        partial_stdout = partial_stdout.decode("utf-8", errors="replace")
    sessions = [e["sessionID"] for e in opencode_events(partial_stdout or "")
                if "sessionID" in e]
    if not sessions:
        return "; no session to interrupt"
    done = subprocess.run(
        ["opencode", "api", "post", "/api/session/%s/interrupt" % sessions[0]],
        cwd=CLI_DIRECTORY, env=env, capture_output=True, text=True,
        timeout=INTERRUPT_TIMEOUT_SECONDS)
    return "; interrupt of %s: %s" % (sessions[0], done.stdout.strip()[:60])


def opencode_ask(model, prompt):
    """The model's answer text, from a closed-book `opencode run`."""
    command = ["opencode", "run", "--format", "json", "--agent",
               "closed-book", "-m", model, prompt]
    # opencode finds its project by $PWD, which a child's cwd leaves as the
    # caller's; without this it does not find the closed-book agent.
    env = dict(os.environ, PWD=CLI_DIRECTORY)
    try:
        done = subprocess.run(
            command, cwd=CLI_DIRECTORY, env=env, capture_output=True,
            text=True, timeout=MODEL_TIMEOUT_SECONDS)
    except subprocess.TimeoutExpired as expired:
        raise ModelError("timeout after %d s%s" % (
            MODEL_TIMEOUT_SECONDS, interrupt_session(expired.stdout, env)))
    events = opencode_events(done.stdout)
    for event in events:
        if event.get("type") == "error":
            message = event.get("error", {}).get("message", event)
            raise ModelError("opencode error: %s" % str(message)[:200])
    if done.returncode != 0:
        raise ModelError("opencode exit %d: %s" % (
            done.returncode, done.stderr.strip()[:200]))
    return "".join(e["part"]["text"] for e in events
                   if e.get("type") == "text").strip()


def provider_endpoint(model, config_path):
    """(base URL, API key) of a model's provider in opencode's config."""
    provider = model.split("/")[0]
    with open(config_path, encoding="utf-8") as f:
        options = json.load(f)["provider"][provider]["options"]
    key_file = re.fullmatch(r"\{file:(.*)\}", options["apiKey"]).group(1)
    with open(os.path.expanduser(key_file), encoding="utf-8") as f:
        return options["baseURL"], f.read().strip()


def http_ask(model, prompt, config_path=OPENCODE_CONFIG):
    """The model's answer from its llama.cpp server's OpenAI endpoint.

    Through opencode a prompt can run away: the request sets no token limit
    and the server keeps generating after the client interrupts (a 28,000
    token answer to a two-line question, 2026-10-24), on a server with one
    slot. This request carries a limit and turns thinking off.
    """
    base_url, key = provider_endpoint(model, config_path)
    body = {"model": model.split("/", 1)[1],
            "messages": [{"role": "user", "content": prompt}],
            "max_tokens": MAX_ANSWER_TOKENS,
            "chat_template_kwargs": {"enable_thinking": False}}
    request = urllib.request.Request(
        base_url + "/chat/completions", data=json.dumps(body).encode(),
        headers={"Authorization": "Bearer " + key,
                 "Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(
                request, timeout=MODEL_TIMEOUT_SECONDS) as reply:
            answer = json.loads(reply.read())
    except TimeoutError:
        raise ModelError("timeout after %d s" % MODEL_TIMEOUT_SECONDS)
    except (OSError, ValueError) as error:
        raise ModelError(str(error))
    choice = answer["choices"][0]
    if choice.get("finish_reason") == "length":
        raise ModelError("answer cut off at %d tokens" % MAX_ANSWER_TOKENS)
    return choice["message"]["content"]


def make_ask(transport):
    """ask(model, prompt) for a transport: `http` sends totoro there."""
    def ask(model, prompt):
        if transport == "http" and model.startswith("totoro/"):
            return http_ask(model, prompt)
        return opencode_ask(model, prompt)
    return ask


def ask_parsed(ask, model, prompt, parse):
    try:
        return parse(ask(model, prompt))
    except ModelError as error:
        return None, "model error: %s" % error


def screen(pairs, ask, screen_model, confirm_model, sink=None):
    """Screen each pair, escalate each answer but `supports`; the results."""
    results = []
    for pair in pairs:
        verdict, reason = ask_parsed(
            ask, screen_model, screen_prompt(pair), parse_verdict)
        if verdict is None:
            verdict = "cannot tell"
        result = dict(dataclasses.asdict(pair), screen=verdict,
                      screen_reason=reason, confirm=None, confirm_reason=None)
        if verdict != "supports":
            if confirm_model is None:
                result["confirm"] = "unavailable"
                result["confirm_reason"] = "no model in the reviewer chain"
            else:
                answer, why = ask_parsed(
                    ask, confirm_model,
                    confirm_prompt(pair, verdict, reason),
                    parse_confirmation)
                result["confirm"] = answer or "unavailable"
                result["confirm_reason"] = why
        results.append(result)
        if sink is not None:
            sink(result)
    return results


def score(results):
    """Hits, misses and false alarms of the labelled results.

    A hit is a wrong citation flagged, a miss a wrong one not flagged, a
    false alarm a right one flagged; `screen` flags every answer but
    `supports`, `confirmed` flags what the stronger model confirmed.
    """
    wrong = [r for r in results if r["label"] == "wrong"]
    right = [r for r in results if r["label"] == "right"]

    def counts(flagged):
        hits = sum(1 for r in wrong if flagged(r))
        return {"hits": hits, "misses": len(wrong) - hits,
                "false_alarms": sum(1 for r in right if flagged(r))}

    return {"wrong": len(wrong), "right": len(right),
            "screen": counts(lambda r: r["screen"] != "supports"),
            "confirmed": counts(lambda r: r["confirm"] == "confirmed")}


# More than WINDOW_BEFORE + MAX_LINES, so a shifted citation's window
# never holds the original line.
SEED_OFFSET = 137


def shift_for(first, offset):
    """The shift that keeps a moved line in the file: up when past offset."""
    return offset if first <= offset else -offset


def seed_line_shift(row, offset):
    """A wrong citation made from a right one: the cited lines moved."""
    return dict(row, first=row["first"] + offset, last=row["last"] + offset,
                label="wrong",
                label_source="seeded: lines shifted by %d" % offset)


def seed_claim_swap(rows):
    """Wrong citations made from right ones: each gets the next one's claim."""
    swapped = []
    for index, row in enumerate(rows):
        other = rows[(index + 1) % len(rows)]
        swapped.append(dict(
            row, claim=other["claim"], label="wrong",
            label_source="seeded: claim of %s on another citation"
            % other["origin"]))
    return swapped


def source_files(repo, names):
    """Repository-relative paths of the files given and those under dirs."""
    found = []
    for name in names:
        full = os.path.join(repo, name)
        if os.path.isdir(full):
            for directory, _, files in sorted(os.walk(full)):
                found.extend(os.path.relpath(os.path.join(directory, f), repo)
                             for f in sorted(files))
        else:
            found.append(name)
    return found


def pair_key(row):
    return (row["origin"], row["source"], row["first"], row["last"],
            row["claim"])


def load_jsonl(path):
    with open(path, encoding="utf-8") as f:
        return [json.loads(line) for line in f if line.strip()]


def cite_fields(row):
    return {f.name: row.get(f.name) for f in dataclasses.fields(Citation)}


def build_pairs(args):
    """([Pair], Counter of skipped reasons) from files or a labelled file."""
    sources = Sources(args.kernel_tree, args.kernel_version, args.repo,
                      args.man_dir)
    skipped = collections.Counter()
    pairs = []
    if args.labels:
        cited = [(Citation(**cite_fields(row)), row.get("label"))
                 for row in load_jsonl(args.labels)]
    else:
        cited = []
        for path in source_files(args.repo, args.paths):
            with open(os.path.join(args.repo, path), encoding="utf-8",
                      errors="replace") as f:
                found, counted = find_citations(path, f.read())
            skipped.update(counted)
            cited.extend((c, None) for c in found)
    for cite, label in cited:
        lines, why = sources.fetch(cite)
        if lines is None:
            skipped[why] += 1
            continue
        pairs.append(Pair(lines=lines, label=label,
                          **dataclasses.asdict(cite)))
    return pairs, skipped


def chain_model():
    """The first available model of the dcfs-reviewer chain, or None."""
    chain = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                         "model_chain.py")
    done = subprocess.run(
        [sys.executable, "-I", chain, "pick", "dcfs-reviewer"],
        capture_output=True, text=True)
    first = done.stdout.split("\n")[0].strip()
    return first if done.returncode == 0 and first else None


def write_jsonl(rows, path):
    out = open(path, "w", encoding="utf-8") if path else sys.stdout
    try:
        for row in rows:
            out.write(json.dumps(row, sort_keys=True) + "\n")
    finally:
        if path:
            out.close()


def report_skips(count, skipped):
    total = sum(skipped.values())
    sys.stderr.write("%d pairs, %d skipped\n" % (count, total))
    for why, number in sorted(skipped.items()):
        sys.stderr.write("  %s: %d\n" % (why, number))


def add_source_arguments(parser):
    parser.add_argument("--repo", default=".", help="the checkout")
    parser.add_argument("--kernel-tree",
                        help="a kernel git tree, or a plain tree of "
                        "--kernel-version")
    parser.add_argument("--kernel-version", help="the version of a plain tree")
    parser.add_argument("--man-dir", default="/usr/share/man")
    parser.add_argument("--labels", help="labelled citations (JSONL) instead "
                        "of files")
    parser.add_argument("paths", nargs="*", help="files or directories of "
                        "the checkout")


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    commands = parser.add_subparsers(dest="command", required=True)
    pairs_cmd = commands.add_parser("pairs", help="list the pairs")
    add_source_arguments(pairs_cmd)
    pairs_cmd.add_argument("--output")
    screen_cmd = commands.add_parser("screen", help="ask the models")
    add_source_arguments(screen_cmd)
    screen_cmd.add_argument(
        "--model",
        help="the screening model (default: the first line of the "
        "dcfs-reviewer chain, as for --confirm-model); "
        "`totoro/qwen3.5-9b` screens first as the measurement's cheap stage")
    screen_cmd.add_argument(
        "--transport", choices=("http", "opencode"), default="http",
        help="how totoro is called, when --model names it: its llama.cpp "
        "endpoint with a token limit (default), or `opencode run --agent "
        "closed-book`")
    screen_cmd.add_argument("--confirm-model",
                            help="default: the dcfs-reviewer chain's pick")
    screen_cmd.add_argument("--output", required=True)
    screen_cmd.add_argument("--resume", action="store_true",
                            help="skip what --output already holds and add "
                            "to it")
    seed_cmd = commands.add_parser(
        "seed", help="make wrong citations from right ones")
    seed_cmd.add_argument("labels", help="labelled citations (JSONL)")
    seed_cmd.add_argument("--shift", type=int, default=0,
                          help="how many of the right ones to move")
    seed_cmd.add_argument("--swap", type=int, default=0,
                          help="how many of the next ones to give claims")
    seed_cmd.add_argument("--offset", type=int, default=SEED_OFFSET)
    seed_cmd.add_argument("--output", required=True)
    score_cmd = commands.add_parser("score", help="count a labelled run")
    score_cmd.add_argument("results")
    args = parser.parse_args(argv)

    if args.command == "score":
        print(json.dumps(score(load_jsonl(args.results)), indent=2))
        return 0
    if args.command == "seed":
        right = [r for r in load_jsonl(args.labels) if r["label"] == "right"]
        write_jsonl(
            [seed_line_shift(r, shift_for(r["first"], args.offset))
             for r in right[:args.shift]]
            + seed_claim_swap(right[args.shift:args.shift + args.swap]),
            args.output)
        return 0
    pairs, skipped = build_pairs(args)
    report_skips(len(pairs), skipped)
    if args.command == "pairs":
        write_jsonl((dataclasses.asdict(p) for p in pairs), args.output)
        return 0
    confirm_model = args.confirm_model or chain_model()
    screen_model = args.model or confirm_model
    if screen_model is None:
        sys.stderr.write("no model: the dcfs-reviewer chain has none "
                         "available and --model is not given\n")
        return 1
    if args.resume and os.path.exists(args.output):
        done = {pair_key(r) for r in load_jsonl(args.output)}
        pairs = [p for p in pairs if pair_key(dataclasses.asdict(p))
                 not in done]
    with open(args.output, "a" if args.resume else "w",
              encoding="utf-8") as out:
        def sink(result):
            out.write(json.dumps(result, sort_keys=True) + "\n")
            out.flush()
        screen(pairs, make_ask(args.transport), screen_model, confirm_model,
               sink)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
