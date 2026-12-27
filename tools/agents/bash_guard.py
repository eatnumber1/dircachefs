#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Refuse the Bash commands our process rules forbid (plan step 25.67).

Claude Code runs this tool as a PreToolUse hook on Bash and Monitor: it reads
the hook's JSON on stdin and, for a command that breaks one of the rules below,
exits 2 with the reasons on stderr, which Claude Code shows to the agent
instead of running the command. Anything else exits 0 and the call proceeds,
with a one-sentence reminder in stdout JSON for kill and pkill commands.
A hook input it cannot read, or any failure of its own, exits 2 as well
(the harness's contract changed, or the guard broke: an allow then would
leave every rule off without a word; F813). See README.md in this
directory for the hook configuration.

    rule-no-pkill-self        pkill/pgrep -f whose pattern matches the shell
    rule-cd-into-lane         a Bazel command in the main checkout, run by a
                              lane agent
    rule-no-bazel-run-fast    bazel run --config=fast
    rule-no-reset-hard-dirty  git reset --hard on a tree with changes
    rule-no-pipe-bazel        bazel piped into tail, head or grep in an &&
                              chain without pipefail
    rule-parallelism-and-budget heavy Bazel outside bazel_gate.py
    rule-no-direct-test-run   a test run outside Bazel: a *_test script or
                              binary, pytest, python -m unittest
    rule-kill-only-your-own   kill, pkill or killall of a process that is
                              not an orphan and not the caller's:
                              the agent CLI that runs the hook,
                              what it started or a session it leads
                              (no other agent CLI between),
                              or a directory under its lane
    rule-no-sed-in-place      sed -i or --in-place
    rule-no-commit-no-verify  git commit or git merge without the commit-msg
                              hook: --no-verify, or commit's -n
    rule-name-the-stash       git stash drop or pop without the entry, or in
                              one command with the stash that made it

The command is split with shlex into simple commands and operators. It is a
guard against a known mistake, not a shell parser: it refuses only what a rule
names and allows whatever it cannot parse (an unbalanced quote, a here-document
that does not end, a `cd` into a variable, an invalid regex).
"""

import dataclasses
import json
import os
import re
import shlex
import subprocess
import sys
import types

# Match the other host tools: isolated Python excludes adjacent modules.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
try:
    import bazel_gate  # noqa: E402
    BAZEL_GATE_FAILURE = None
except (Exception, SystemExit) as error:  # F1132: a broken module
    # The hook runs the main checkout's copy, so a dirty or half-edited
    # main checkout whose bazel_gate does not import would make the hook
    # fail, and with onFailure block every Bash call in every lane is
    # refused. Every rule
    # that needs no import stays in force instead, and a Bazel command
    # outside the wrapper is refused naming this failure. The stand-in knows
    # no startup syntax and no free command.
    bazel_gate = types.SimpleNamespace(
        NO_ACTION=(), command_parts=lambda argv: (None, list(argv)))
    BAZEL_GATE_FAILURE = "%s: %s" % (type(error).__name__, error)

# Where each rule is written, relative to the repository root: its rule file
# under docs/rules/.
RULE_FILE = {
    "rule-no-pkill-self": "docs/rules/agents/no-pkill-self.md",
    "rule-cd-into-lane": "docs/rules/agents/cd-into-lane.md",
    "rule-no-bazel-run-fast": "docs/rules/process/no-bazel-run-fast.md",
    "rule-no-reset-hard-dirty": "docs/rules/process/no-reset-hard-dirty.md",
    "rule-no-pipe-bazel": "docs/rules/process/no-pipe-bazel.md",
    "rule-parallelism-and-budget":
        "docs/rules/process/parallelism-and-budget.md",
    "rule-no-direct-test-run": "docs/rules/process/no-direct-test-run.md",
    "rule-kill-only-your-own": "docs/rules/process/kill-only-your-own.md",
    "rule-no-sed-in-place": "docs/rules/agents/no-sed-in-place.md",
    "rule-no-commit-no-verify": "docs/rules/process/no-commit-no-verify.md",
    "rule-name-the-stash": "docs/rules/process/name-the-stash.md",
}

# What each rule asks of an agent, in one sentence, so an agent can learn the
# rules before bash_guard refuses a command, and a refusal ends a claude run
# (F232); a rule with no summary fails bash_guard_test.
RULE_SUMMARY = {
    "rule-no-pkill-self":
        "List processes with `ps -eo pid,args | grep '[x]yz'` (bracket the "
        "first letter) or an anchored `pgrep -af '^cmd ...'`; never "
        "`pgrep -f` or `pkill -f` with a pattern that appears in your own "
        "command line.",
    "rule-cd-into-lane":
        "Start every command that runs Bazel with `cd` into your lane; "
        "never run Bazel from the main checkout.",
    "rule-no-bazel-run-fast":
        "Never `bazel run --config=fast` (a test-only config); a flag for "
        "the tool goes after `--`.",
    "rule-no-reset-hard-dirty":
        "Never `git reset --hard` on a tree with uncommitted tracked "
        "changes; commit or stash first.",
    "rule-no-pipe-bazel":
        "Never pipe Bazel through `tail`, `head` or `grep` in an `&&` chain; "
        "redirect to a file or `set -o pipefail` first.",
    "rule-parallelism-and-budget":
        "Run heavy Bazel commands as `python3 -I %s bazel ...`." %
        "tools/agents/bazel_gate.py",
    "rule-no-direct-test-run":
        "Run a test only through Bazel, as `python3 -I %s bazel test "
        "//pkg:target`; never run a *_test.py, *_test.sh or test binary "
        "(or pytest, or `python3 -m unittest`) directly." %
        "tools/agents/bazel_gate.py",
    "rule-kill-only-your-own":
        "Signal only a process your own agent started (the nearest agent "
        "CLI above the hook, or its descendants) or one whose working "
        "directory is under your own lane; never kill another lane's run.",
    "rule-no-sed-in-place":
        "Never `sed -i` or `--in-place`, not even as a no-op on /dev/null: "
        "edit with the Edit tool.",
    "rule-no-commit-no-verify":
        "Never `git commit --no-verify` (or `-n`) or `git merge "
        "--no-verify`: the history gate runs the commit-msg hook's check "
        "again; change the message to what it asks for.",
    "rule-name-the-stash":
        "Name the entry that `git stash drop` or `git stash pop` takes "
        "(`stash@{N}`), read from a `git stash list` that ran after the "
        "stash was made, in an earlier command.",
}

SUBSTITUTIONS = {"<(", ">("}
OPERATORS = {"&&", "||", ";", ";;", "|", "|&", "&", "\n", "(", ")"}
PIPES = {"|", "|&"}
ENV_ASSIGNMENT = re.compile(r"[A-Za-z_][A-Za-z0-9_]*=")
# Words that run the next word as the command.
WRAPPERS = {"time", "command", "exec", "nohup", "env", "sudo", "!"}
BAZELS = {"bazel", "bazelisk"}
BAZEL_GATE = "tools/agents/bazel_gate.py"
PAGERS = {"tail", "head", "grep"}
# Shells whose -c option runs a script string.
SHELLS = {"sh", "bash", "zsh", "dash"}
# Subcommands that leave tracked files clean for a later `git reset --hard`;
# `add`, `merge`, `pull` and the like leave the changes in the tree.
GIT_CLEANERS = {"checkout", "commit", "reset", "restore", "stash", "switch"}
# Options of pgrep and pkill that take a value (procps-ng).
PGREP_SHORT_WITH_VALUE = set("dFgGPstuUrON")
PGREP_LONG_WITH_VALUE = {
    "--euid", "--uid", "--group", "--pgroup", "--parent", "--session",
    "--terminal", "--pidfile", "--delimiter", "--runstates", "--older",
    "--signal", "--nslist", "--ns", "--cgroup",
}


@dataclasses.dataclass
class Refusal:
    rule: str
    message: str


@dataclasses.dataclass
class Simple:
    """One simple command and the operator that precedes it."""
    words: list
    op_before: str
    redirects: list = dataclasses.field(default_factory=list)


def refuse(rule, what, fix):
    return Refusal(
        rule, "bash_guard: refused (%s, see %s): %s Fix: %s" %
        (rule, RULE_FILE[rule], what, fix))


# shlex strips quotes, so a quoted `|` would look like a pipe. Operator
# characters in a quoted span or after a backslash are swapped for private-use
# characters before splitting; parse() swaps them back in each word.
OPERATOR_CHARS = ";&|()<>\n"
# What a word ends at: a `#` begins a comment only after one of these.
WORD_ENDS = set(OPERATOR_CHARS + " \t\r")
MASKED = {c: chr(0xE000 + i) for i, c in enumerate(OPERATOR_CHARS)}
UNMASK = str.maketrans({m: c for c, m in MASKED.items()})


def mask_quoted_operators(command):
    out = []
    quote = ""
    escaped = False
    for c in command:
        if escaped:
            escaped = False
            out.append(MASKED.get(c, c))
        elif c == "\\" and quote != "'":
            escaped = True
            out.append(c)
        elif quote:
            quote = "" if c == quote else quote
            out.append(MASKED.get(c, c))
        else:
            if c in "'\"":
                quote = c
            out.append(c)
    return "".join(out)


# A here-document's operator and delimiter, at the operator; and not `<<<`.
HERE_DOCUMENT = re.compile(
    r"<<(?!<)(-?)[ \t]*((?:'[^']*'|\"[^\"]*\"|\\.|[^\s;&|()<>'\"\\])+)")


def after_bodies(command, at, delimiters):
    """Returns where the bodies that begin at `at` end, or None if one does
    not."""
    for tabs, delimiter in delimiters:
        line = None
        while line != delimiter:
            if at >= len(command):
                return None
            end = command.find("\n", at)
            end = len(command) if end < 0 else end
            line = command[at:end]
            if tabs:
                line = line.lstrip("\t")
            at = end + 1
    return at


def without_text(command):
    """Returns the command with its continued lines joined, less its comments
    and its here-documents, whose bodies are text and no commands; or None if
    a here-document does not end."""
    out = []
    delimiters = []
    quote = ""
    i = 0
    while i < len(command):
        c = command[i]
        if c == "\\" and quote != "'":
            if quote or command[i:i + 2] != "\\\n":
                out.append(command[i:i + 2])
            i += 2
            continue
        if quote:
            quote = "" if c == quote else quote
        elif c in "'\"":
            quote = c
        elif command.startswith("<<<", i):
            out.append("<<<")
            i += 3
            continue
        elif found := HERE_DOCUMENT.match(command, i):
            delimiters.append((found[1], re.sub(r"['\"\\]", "", found[2])))
            out.append(" ")
            i = found.end()
            continue
        elif c == "#" and (not out or out[-1] in WORD_ENDS):
            end = command.find("\n", i)
            i = len(command) if end < 0 else end
            continue
        elif c == "\n" and delimiters:
            i = after_bodies(command, i + 1, delimiters)
            if i is None:
                return None
            delimiters = []
            out.append(c)
            continue
        out.append(c)
        i += 1
    return None if delimiters else "".join(out)


def tokenize(command):
    """Returns the tokens of the command, or None if it cannot be parsed."""
    masked = re.sub(r"(^|[\s;&|()])[0-9]+(?=[<>])", r"\1",
                    mask_quoted_operators(command))
    lex = shlex.shlex(masked, posix=True,
                      punctuation_chars=OPERATOR_CHARS)
    lex.whitespace = " \t\r"
    lex.whitespace_split = True
    lex.commenters = ""
    try:
        return list(lex)
    except ValueError:
        return None


REDIRECTS = {"<<<", "&>>", "&>", "<&", ">&", "<>", ">>", ">|", "<", ">"}
OPERATOR_RUN = re.compile(
    r"[<>]\(|&&|\|\||\|&|;;|<<<|&>>|&>|[<>]&|<>|>>|>\||[;&|()<>\n]")


def split_operator_runs(tokens):
    """Splits a run of operator characters, such as `&&\\n`, into operators."""
    for token in tokens:
        if token and set(token) <= set(OPERATOR_CHARS):
            yield from OPERATOR_RUN.findall(token)
        else:
            yield token


def parse(command):
    """Returns the simple commands of the command, or None to allow it."""
    command = without_text(command)
    tokens = None if command is None else tokenize(command)
    if tokens is None:
        return None
    return read_commands(split_operator_runs(tokens))


def read_commands(tokens, substituted=False):
    """Returns the simple commands of the tokens, to the `)` that ends them if
    they are those of a `<(...)` or `>(...)`. The commands of one inside come
    after the chain that it is in, so that they part no pipeline."""
    simples = []
    inner = []
    words = []
    pending = ";" if substituted else ""
    redirects = []
    skip_target = False
    depth = 0
    for token in tokens:
        if token in SUBSTITUTIONS:
            inner += read_commands(tokens, substituted=True)
            token += ")"  # the word that the shell puts there
        if skip_target:
            skip_target = False
            redirects.append(token.translate(UNMASK))
        elif token in OPERATORS:
            if words or redirects:
                simples.append(Simple(words, pending, redirects))
                words = []
                redirects = []
                pending = ";" if token in ("\n", "(", ")") else token
            elif token not in ("\n", "(", ")"):
                pending = token
            if token in (";", ";;", "&") or (token == "\n" and pending == ";"):
                simples += inner
                inner = []
            if token == ")" and substituted and depth == 0:
                break
            depth += {"(": 1, ")": -1}.get(token, 0)
        elif token in REDIRECTS:
            skip_target = True
        else:
            words.append(token.translate(UNMASK))
    if words or redirects:
        simples.append(Simple(words, pending, redirects))
    return simples + inner


def command_index(words):
    """Returns the index of the word that names the command, or None."""
    i = 0
    while i < len(words):
        word = words[i]
        if ENV_ASSIGNMENT.match(word) or word in WRAPPERS or (
                i > 0 and word.startswith("-") and words[0] in WRAPPERS):
            i += 1
        else:
            return i
    return None


def name_of(simple):
    i = command_index(simple.words)
    return None if i is None else os.path.basename(simple.words[i])


def args_of(simple):
    return simple.words[command_index(simple.words) + 1:]


def resolve_cd(simple, cwd, home):
    """Returns the directory after a `cd`, or None if it cannot be known."""
    args = [a for a in args_of(simple) if a != "--"]
    target = args[0] if args else "~"
    if target == "~" or target.startswith("~/"):
        target = home + target[1:]
    elif target.startswith("$HOME"):
        target = home + target[len("$HOME"):]
    if re.search(r"[$`*?]", target) or target.startswith("-"):
        return None
    if not os.path.isabs(target):
        if cwd is None:
            return None
        target = os.path.join(cwd, target)
    return os.path.normpath(target)


def in_main_checkout(cwd, main):
    return cwd == main or (cwd.startswith(main + "/") and
                           not cwd.startswith(main + "/lanes/"))


def lane_of_project(project_dir):
    """Returns (main checkout, lane directory or None) for the session."""
    index = project_dir.find("/lanes/lane-")
    if index < 0:
        return os.path.normpath(project_dir), None
    return project_dir[:index], os.path.normpath(project_dir)


def check_pgrep(simple, command):
    """rule-no-pkill-self: a -f pattern that matches the shell's own line.

    The shell that runs the command has the whole command in its command
    line, so a pattern that matches the command text kills (or reports) that
    shell.
    """
    full = ignore_case = exact = False
    positional = []
    args = args_of(simple)
    i = 0
    while i < len(args):
        arg = args[i]
        i += 1
        if arg == "--":
            positional += args[i:]
            break
        if arg.startswith("--"):
            name = arg.split("=", 1)[0]
            full |= name == "--full"
            ignore_case |= name == "--ignore-case"
            exact |= name == "--exact"
            if name in PGREP_LONG_WITH_VALUE and "=" not in arg:
                i += 1
        elif arg.startswith("-") and len(arg) > 1:
            for j, letter in enumerate(arg[1:], 1):
                if letter in PGREP_SHORT_WITH_VALUE:
                    if j == len(arg) - 1:
                        i += 1
                    break
                full |= letter == "f"
                ignore_case |= letter == "i"
                exact |= letter == "x"
        else:
            positional.append(arg)
    if not full or exact or not positional:
        return None
    try:
        matched = re.search(positional[0], command,
                            re.IGNORECASE if ignore_case else 0)
    except re.error:
        return None
    if not matched:
        return None
    name = name_of(simple)
    return refuse(
        "rule-no-pkill-self",
        "`%s -f %s` matches your own command line, so it matches (and "
        "`pkill` kills) your own shell." % (name, positional[0]),
        "anchor the pattern, as in `pgrep -f '^bazel\\(name\\)'`, or kill by "
        "PID.")


class ProcUnreadable(Exception):
    """A /proc entry that exists but cannot be read or understood."""


class Procs:
    """The process table (/proc) as bash_guard reads it, for the kill rule.

    The caller is the process that runs the hook (pid, default this one): a
    process is the caller's when it is the nearest agent CLI above the hook
    or a descendant of it, or in a session that agent leads, and no other
    agent CLI sits between it and the caller (a process's owner is the
    nearest agent CLI above it, F851: an agent may stop the worker it
    started, not what runs inside the worker). Anything else is another
    agent's or another user's.
    """

    def __init__(self, root="/proc", pid=None):
        self.root = root
        self.pid = os.getpid() if pid is None else pid
        self._caller = None
        self.notes = []  # what was allowed as an orphan, for the agent

    def _read(self, pid, name, binary=False):
        """Returns the file's content, or None if the process is gone."""
        path = os.path.join(self.root, str(pid), name)
        try:
            with open(path, "rb" if binary else "r", encoding=(
                    None if binary else "utf-8"), errors=(
                    None if binary else "replace")) as f:
                return f.read()
        except (FileNotFoundError, ProcessLookupError):
            return None
        except OSError as error:
            raise ProcUnreadable("%s: %s" % (path, error.strerror)) from error

    def stat(self, pid):
        """Returns (ppid, session) of pid, or None if it is gone."""
        text = self._read(pid, "stat")
        if text is None:
            return None
        try:
            fields = text.rpartition(")")[2].split()
            return int(fields[1]), int(fields[3])
        except (IndexError, ValueError) as error:
            raise ProcUnreadable("/proc/%s/stat is garbled" % pid) from error

    def cwd(self, pid):
        """Returns the working directory of pid; raises if unreadable."""
        path = os.path.join(self.root, str(pid), "cwd")
        try:
            target = os.readlink(path)
        except (FileNotFoundError, ProcessLookupError):
            raise ProcUnreadable("%s is gone" % path) from None
        except OSError as error:
            raise ProcUnreadable("%s: %s" % (path, error.strerror)) from error
        if target.endswith(" (deleted)"):
            target = target[:-len(" (deleted)")]
        return target

    def ancestors(self, pid):
        seen = []
        while len(seen) < 64:
            entry = self.stat(pid)
            if entry is None or entry[0] <= 0 or entry[0] in seen:
                break
            pid = entry[0]
            seen.append(pid)
        return seen

    def caller(self):
        """Returns (session or None, anchor): the caller is the nearest
        agent CLI above the hook (Main's ruling of 2026-11-10, F838: the
        session's top is russ's login or tmux shell, shared by every
        interactive session and every worker started under it).
        The session counts only when that agent leads it. With no agent
        above (the hook run by hand): the hook's parent when it leads no
        session, else no anchor at all, and never a session (F852)."""
        if self._caller is None:
            entry = self.stat(self.pid)
            if entry is None:
                raise ProcUnreadable("the hook's own /proc entry is gone")
            for ancestor in self.ancestors(self.pid):
                text = self.command_line(ancestor)
                if text is not None and AGENT_CLI.search(text):
                    above = self.stat(ancestor)
                    self._caller = (
                        ancestor if above and above[1] == ancestor else None,
                        ancestor)
                    return self._caller
            self.notes.append(
                "no agent CLI found above the hook: its parent and what it "
                "started are the caller's when it leads no session (a login "
                "or tmux shell is shared by every process under it); "
                "otherwise, or with no parent, only a process in your own "
                "lane or an orphan is yours")
            parent = entry[0]
            led = self.stat(parent) if parent > 0 else None
            # A session leader is never the anchor: the pane shell of a hook
            # run by hand is shared by every process started under it (F852).
            self._caller = (
                None, parent if led is not None and led[1] != parent
                else None)
        return self._caller

    def owner_agent(self, pid):
        """The nearest agent CLI above pid, or None (pid's owner, F851): a
        script between an agent and the worker CLI it starts is no owner:
        the worker is the agent's."""
        for ancestor in self.ancestors(pid):
            text = self.command_line(ancestor)
            if text is not None and AGENT_CLI.search(text):
                return ancestor
        return None

    def is_callers(self, pid):
        entry = self.stat(pid)
        if entry is None:
            return True
        session, top = self.caller()
        owner = self.owner_agent(pid)
        if pid != top and owner is not None and owner != top:
            return False
        return (session is not None and entry[1] == session) or (
            pid == top or top in self.ancestors(pid))

    def launcher(self, pid):
        """Returns who started pid, or None when that is not recorded or
        the environment cannot be read (F1108). A session's CLI sets
        CLAUDE_CODE_SESSION_ID, which its runs inherit (Brooks,
        2026-11-19): ("session", id). DCFS_DISPATCHER is a display name that
        can collide, so it is never the key."""
        try:
            raw = self._read(pid, "environ", binary=True)
        except ProcUnreadable:
            return None
        name = b"CLAUDE_CODE_SESSION_ID="
        for entry in (raw or b"").split(b"\0"):
            if entry.startswith(name) and len(entry) > len(name):
                return ("session",
                        entry[len(name):].decode("utf-8", "replace"))
        return None

    def same_launcher(self, pid):
        """Whether pid was started by the same session as the
        caller: a session's runs, and their children, are its own in
        every lane (F1108; the cwd of the process and of its ancestors is
        not read)."""
        mine = self.launcher(self.pid)
        return mine is not None and self.launcher(pid) == mine

    def uid_of(self, pid):
        path = os.path.join(self.root, str(pid))
        try:
            return os.stat(path).st_uid
        except OSError as error:
            raise ProcUnreadable("%s: %s" % (path, error.strerror)) from error

    def command_line(self, pid):
        """Returns the command line of pid (its name if empty), or None."""
        raw = self._read(pid, "cmdline", binary=True)
        if raw is None:
            return None
        text = raw.replace(b"\0", b" ").decode("utf-8", "replace").strip()
        return text or (self._read(pid, "comm") or "").strip()

    def comm(self, pid):
        """Returns the name of pid, or "?" if it is gone."""
        return (self._read(pid, "comm") or "?").strip()

    def session_members(self, session):
        found = []
        for entry in sorted(os.listdir(self.root)):
            if entry.isdigit():
                stat = self.stat(int(entry))
                if stat is not None and stat[1] == session:
                    found.append(int(entry))
        return found

    def attributed_cwd(self, pid, cwd, repository=None):
        """Returns cwd if it is in a lane or in the repository, else the
        first lane directory among pid's ancestors (a Bazel test runs in
        the output base; its server's directory is the lane), else cwd."""
        if LANE_IN_PATH.search(cwd + "/") or (
                repository and under(os.path.normpath(cwd), repository)):
            return cwd
        for ancestor in self.ancestors(pid):
            try:
                above = self.cwd(ancestor)
            except ProcUnreadable:
                continue
            if LANE_IN_PATH.search(above + "/"):
                return above
        return cwd

    def live_agent_in_lane(self, lane):
        """True if an agent of the caller's user is, or has a descendant
        that is, in lane: a Main-started subagent has the main checkout as
        its directory and its shells cd into a lane."""
        for entry in sorted(os.listdir(self.root)):
            if not entry.isdigit():
                continue
            pid = int(entry)
            try:
                mine = os.stat(os.path.join(
                    self.root, entry)).st_uid == os.getuid()
            except OSError:
                continue
            if not mine:
                continue
            try:
                found = LANE_IN_PATH.search(self.cwd(pid) + "/")
            except ProcUnreadable:
                if self.stat(pid) is None:
                    continue  # it exited while we looked
                raise
            if not found or found.group(1) != lane:
                continue
            for other in (pid, *self.ancestors(pid)):
                text = self.command_line(other)
                if text is not None and AGENT_CLI.search(text):
                    return True
        return False

    def orphan_case(self, pid, cwd):
        """Says why pid is an orphan whose owner is provably gone, or None.

        A run of ours (the caller's user, a working directory in a lane)
        whose session leader is dead or that was reparented to init or a
        subreaper, with no agent (Claude Code, OpenCode, agy) alive as the
        process, an ancestor, in its session or with that lane as its
        directory.
        """
        entry = self.stat(pid)
        lane = LANE_IN_PATH.search(cwd + "/")
        if entry is None or not lane or self.uid_of(pid) != os.getuid():
            return None
        parent, session = entry
        if session != pid and self.stat(session) is None:
            case = "its session leader %d is gone" % session
        elif parent == 1:
            case = "it was reparented to init"
        else:
            above = self._read(parent, "comm")
            if above is None or above.strip() not in SUBREAPERS:
                return None
            case = "it was reparented to a subreaper (%s %d)" % (
                above.strip(), parent)
        for other in {pid, *self.ancestors(pid),
                      *self.session_members(session)}:
            text = self.command_line(other)
            if text is not None and AGENT_CLI.search(text):
                return None
        # Every Bash shell is its own session, so a backgrounded run outlives
        # its shell and is reparented: not abandoned while an agent lives in
        # its lane.
        if self.live_agent_in_lane(lane.group(1)):
            return None
        return case

    def matching(self, pattern, full=False, exact=False, ignore_case=False,
                 regex=True):
        """Returns the pids pkill (or killall) would signal."""
        flags = re.IGNORECASE if ignore_case else 0
        wanted = re.compile(pattern if regex else re.escape(pattern), flags)
        found = []
        for entry in sorted(os.listdir(self.root)):
            if not entry.isdigit() or int(entry) == self.pid:
                continue
            if full:
                raw = self._read(entry, "cmdline", binary=True)
                text = None if raw is None else raw.replace(
                    b"\0", b" ").decode("utf-8", "replace").strip()
            else:
                text = self._read(entry, "comm")
                text = None if text is None else text.rstrip("\n")
            if text is None:
                continue
            hit = wanted.fullmatch(text) if exact else wanted.search(text)
            if hit:
                found.append(int(entry))
        return found


# Parents an orphan is reparented to, besides init (pid 1).
SUBREAPERS = {"systemd", "init"}
# The command line of an agent CLI (Claude Code, OpenCode, agy): the only
# owner of a process.
AGENT_CLI = re.compile(
    r"^(\S*/)?(claude|opencode(\.exe)?|agy)( |$)|"  # argv[0]
    r"^\S*/claude/versions/[^ /]+( |$)|"  # a native install, by its path
    r"claude-code/cli\.js")
LANE_IN_PATH = re.compile(r"/lanes/(lane-[0-9]+)(?:\.gate)?(?:/|$)")
SIGNAL_WORD = re.compile(r"-([0-9]+|SIG[A-Z0-9+]+|[A-Z][A-Z0-9+]+)$")
# pkill and killall options that do not change which processes match.
PKILL_PLAIN = set("fxiel")
PKILL_LONG_PLAIN = {"--full", "--exact", "--ignore-case", "--echo",
                    "--list-name", "--list-full", "--signal"}
KILLALL_PLAIN = set("eIiqvwlrV")
# POSIX ERE (GNU) constructs whose meaning in Python differs: a backslash
# before anything but punctuation that is a literal in both (\< \> \' \`
# \d \A \Z ...), and a bracket class, equivalence class or collating symbol.
ERE_ONLY = re.compile(r"\\[^.\[\](){}*+?|^$\\/\- ]|\[[:=.]")
# A backslash inside a bracket expression: a literal in an ERE, an escape in
# Python (`[\.]`, `a[\]]`).
BRACKET_SCAN = re.compile(r"\\.|\[(\^?\]?[^\]]*)\]?|[^\\\[]+|.", re.S)
COMM_LENGTH = 15  # TASK_COMM_LEN - 1: what /proc/PID/comm keeps of a name


def bracket_backslash(pattern):
    """Returns whether pattern has a backslash between a [ and its ].

    One pass, so a long run of brackets costs one scan."""
    return any("\\" in found.group(1) for found in
               BRACKET_SCAN.finditer(pattern) if found.group(1))


def own_directories(project_dir):
    """Returns (directories, excluded prefix) the caller's lane covers."""
    if not project_dir:
        return [], None
    project = os.path.normpath(project_dir)
    main, lane = lane_of_project(project)
    if lane is not None:
        return [lane, lane + ".gate"], None
    return [main], main + "/lanes/"


def under(path, directory):
    return path == directory or path.startswith(directory + "/")


def in_own_lane(cwd, project_dir):
    """True if cwd is under the caller's lane (or its .gate tree); for the
    main checkout, under it but not under one of its lanes."""
    cwd = os.path.normpath(cwd)
    directories, excluded = own_directories(project_dir)
    if excluded is not None and (cwd + "/").startswith(excluded):
        return False
    return any(under(cwd, directory) for directory in directories)


def owner_of(cwd, project_dir):
    found = LANE_IN_PATH.search(cwd + "/")
    if found:
        return found.group(1)
    main = lane_of_project(os.path.normpath(project_dir))[0] if project_dir \
        else None
    if main and under(cwd, main):
        return "the main checkout"
    return "no lane (working directory %s)" % cwd


def signalled_pids(name, args):
    """Returns (pids, specs, problem): who `kill`, `pkill` or `killall`
    would signal. pids is a list of ints for kill; for pkill and killall
    each spec is (pattern, full, exact, ignore_case, regex)."""
    if name == "kill":
        pids, positional_only, signal_seen, i = [], False, False, 0
        operands = signal_zero = False
        while i < len(args):
            arg = args[i]
            i += 1
            if signal_zero and (positional_only or not arg.startswith("-")):
                # The last signal option is 0 (bash parses -s and -n after
                # -0): a check for existence, which signals nothing.
                return [], [], None
            if not positional_only and operands and arg.startswith("-"):
                # bash ends option parsing at the first operand: `-1` is
                # then a process group and `-l` no longer lists.
                return None, [], (
                    "`%s` follows a PID, where bash reads it as a process "
                    "group or an error" % arg)
            if not positional_only and arg == "--":
                positional_only = True
            elif not positional_only and arg.startswith("-"):
                if arg in ("-l", "-L", "--list", "-t", "--table"):
                    return [], [], None
                if re.fullmatch(r"-[0-9]+", arg) and signal_seen:
                    # After the signal, -N is a process group (-1: all).
                    return None, [], (
                        "`%s` names a process group, which cannot be "
                        "resolved here" % arg)
                signal_seen = True
                signal_zero = arg == "-0"
                if arg in ("-s", "-n", "--signal") and i < len(args):
                    signal_zero = args[i] == "0"
                    i += 1
            elif arg.startswith("%"):
                operands = True
            elif arg.isdigit() and int(arg) > 0:
                operands = True
                pids.append(int(arg))
            else:
                return None, [], (
                    "`%s` names a process that cannot be resolved here (a "
                    "variable, a command substitution, a process group)"
                    % arg)
        if signal_zero:
            return [], [], None
        return pids, [], None
    full = exact = ignore_case = False
    regex = name == "pkill"
    positional = []
    i = 0
    while i < len(args):
        arg = args[i]
        i += 1
        if arg == "--":
            positional += args[i:]
            break
        if i == 1 and SIGNAL_WORD.match(arg):
            continue
        if arg.startswith("--"):
            option = arg.split("=", 1)[0]
            if option == "--signal" and "=" not in arg:
                i += 1
            elif option in ("--regexp",) and name == "killall":
                regex = True
            elif option not in PKILL_LONG_PLAIN:
                return None, [], (
                    "`%s` selects processes by more than a name" % arg)
            full |= option == "--full"
            exact |= option == "--exact"
            ignore_case |= option == "--ignore-case"
        elif arg.startswith("-") and len(arg) > 1:
            for j, letter in enumerate(arg[1:], 1):
                if name == "killall" and letter == "s":
                    if j == len(arg) - 1:
                        i += 1
                    break
                if letter not in (KILLALL_PLAIN if name == "killall"
                                  else PKILL_PLAIN):
                    return None, [], (
                        "`-%s` selects processes by more than a name"
                        % letter)
                full |= letter == "f"
                exact |= letter == "x"
                # killall -i asks for confirmation; -I ignores case.
                ignore_case |= letter == ("I" if name == "killall" else "i")
                regex |= letter == "r" and name == "killall"
        else:
            positional.append(arg)
    if name == "killall":
        exact = not regex  # killall -r searches; otherwise the name is whole
    else:
        positional = positional[:1]  # pkill takes one pattern
    if not positional:
        return None, [], "it names no pattern"
    specs = []
    for pattern in positional:
        if name == "killall" and "/" in pattern:
            return None, [], (
                "`%s` names an executable, which killall matches by file "
                "and the guard cannot" % pattern)
        if name != "killall" or regex:  # else a name, compared whole
            if ERE_ONLY.search(pattern) or bracket_backslash(pattern):
                return None, [], (
                    "`%s` uses extended-regular-expression syntax (a word "
                    "boundary, a bracket class or a backslash inside a "
                    "bracket) that Python reads differently" % pattern)
            try:
                re.compile(pattern)
            except re.error:
                return None, [], "its pattern is not a regular expression"
        if name == "killall" and not regex and len(pattern) > COMM_LENGTH:
            # killall compares the 15 characters /proc keeps of the name.
            pattern = pattern[:COMM_LENGTH]
        specs.append((pattern, full, exact, ignore_case, regex))
    return None, specs, None


KILL_NAMES = ("kill", "pkill", "killall")
# Words that come before the command in a compound command.
RESERVED = {"do", "then", "else", "elif", "{", "if", "while", "until"}
# Programs that run the rest of their command line as a command: the
# options that take a value, and the positional words before the command.
PREFIXES = {
    "time": (set(), 0), "command": (set(), 0), "nohup": (set(), 0),
    "!": (set(), 0), "builtin": (set(), 0), "busybox": (set(), 0),
    "setsid": (set(), 0), "chrt": (set(), 1), "taskset": (set(), 1),
    "exec": ({"-a"}, 0),
    "env": ({"-u", "-C", "--unset", "--chdir"}, 0),
    "sudo": ({"-u", "-g", "-h", "-p", "-C", "-D", "-R", "-T", "-U",
              "--user", "--group", "--host", "--prompt", "--chdir",
              "--chroot", "--other-user"}, 0),
    "timeout": ({"-s", "-k", "--signal", "--kill-after"}, 1),
    "nice": ({"-n", "--adjustment"}, 0),
    "ionice": ({"-c", "-n", "-p", "-P", "-u", "--class", "--classdata"}, 0),
    "stdbuf": ({"-i", "-o", "-e", "--input", "--output", "--error"}, 0),
    "flock": ({"-w", "-E", "--timeout", "--conflict-exit-code"}, 1),
}
# Programs that build a command line from standard input, and the options
# of theirs that take a value.
FEEDERS = {"xargs": {"-n", "-I", "-L", "-P", "-s", "-d", "-E", "-a", "-l",
                     "--max-args", "--max-procs", "--delimiter"},
           "parallel": {"-j", "-n", "-N", "-S", "-a", "-I", "--jobs"}}


def real_command(words):
    """Returns words from the command a prefix, a reserved word or an
    environment assignment leads to (`timeout 5 sudo -u x kill 1` gives
    `kill 1`), or [] if none."""
    i = 0
    while i < len(words):
        word = words[i]
        spec = PREFIXES.get(os.path.basename(word))
        if word == "function":
            i += 2  # `function NAME`, then the body
        elif ENV_ASSIGNMENT.match(word) or word in RESERVED:
            i += 1
        elif spec is None:
            return words[i:]
        else:
            values, positionals = spec
            i += 1
            while i < len(words) and words[i].startswith("-") and (
                    len(words[i]) > 1):
                i += 2 if words[i] in values else 1
            i += positionals
            if os.path.basename(word) == "flock" and words[i:i + 1] in (
                    ["-c"], ["--command"]) and i + 1 < len(words):
                return ["sh", "-c", words[i + 1]]
    return []


def check_kill(simple, procs, project_dir):
    """rule-kill-only-your-own: a signal for a process that is not the
    caller's (Main's ruling of 2026-11-10, F838: an agent killed another
    agent's //tools/... test run without checking whose it was)."""
    words = real_command(simple.words)
    if not words:
        return None
    name, args = os.path.basename(words[0]), words[1:]
    script = shell_script(name, args)
    for inner in (parse(script) if script else None) or []:
        found = check_kill(inner, procs, project_dir)
        if found:
            return found
    fix = ("leave it to its owner; stop only a process you started, or one "
           "whose working directory (`ls -l /proc/PID/cwd`) is under your "
           "own lane.")
    if name in FEEDERS:
        rest, j = args, 0
        while j < len(rest) and rest[j].startswith("-") and len(rest[j]) > 1:
            j += 2 if rest[j] in FEEDERS[name] else 1
        fed = real_command(rest[j:])
        if fed and os.path.basename(fed[0]) in KILL_NAMES:
            return refuse(
                "rule-kill-only-your-own",
                "`%s` cannot be checked: %s builds the kill from standard "
                "input, so the guard cannot tell whose processes it "
                "signals." % (" ".join(words), name),
                "name the processes by PID as plain numbers, after "
                "checking whose they are: %s" % fix)
        return check_kill(Simple(fed, simple.op_before), procs, project_dir) \
            if fed else None
    if name not in KILL_NAMES:
        return None
    text = " ".join(words)
    pids, specs, problem = signalled_pids(name, args)
    if procs is None:
        procs = Procs()
    repository = (lane_of_project(os.path.normpath(project_dir))[0]
                  if project_dir else None)
    if problem:
        return refuse(
            "rule-kill-only-your-own",
            "`%s` cannot be checked: %s, so the guard cannot tell whose "
            "process it signals." % (text, problem),
            "name the processes by PID as plain numbers, after checking "
            "whose they are: %s" % fix)
    try:
        pids = list(pids or [])
        for spec in specs:
            pids += procs.matching(*spec)
        foreign = []
        for pid in dict.fromkeys(pids):
            if procs.stat(pid) is None or procs.same_launcher(pid) \
                    or procs.is_callers(pid):
                continue
            cwd = procs.attributed_cwd(pid, procs.cwd(pid), repository)
            if in_own_lane(cwd, project_dir):
                continue
            case = procs.orphan_case(pid, cwd)
            if case:
                procs.notes.append(
                    "orphan: kill allowed for %d (%s, owner %s): %s, and no "
                    "agent is alive above it, in its session or in its "
                    "lane." % (
                        pid, procs.comm(pid),
                        owner_of(cwd, project_dir), case))
                continue
            comm = procs.comm(pid)
            foreign.append("%d (%s, owner %s)" % (
                pid, comm, owner_of(cwd, project_dir)))
    except ProcUnreadable as error:
        return refuse(
            "rule-kill-only-your-own",
            "`%s`: cannot tell whose process it signals (%s)." % (
                text, error),
            "an unreadable process entry is treated as not yours: %s" % fix)
    if not foreign:
        return None
    return refuse(
        "rule-kill-only-your-own",
        "`%s` would signal %s, which %s not started by your agent or under "
        "your lane." % (text, ", ".join(foreign),
                   "is" if len(foreign) == 1 else "are"),
        fix)


FIND_EXEC = {"-exec", "-execdir", "-ok", "-okdir"}
SED_LONG_WITH_VALUE = {"--expression", "--file", "--line-length"}


def edits_in_place(args):
    """Whether sed's arguments hold -i or --in-place, in any way GNU sed
    takes it: with a suffix, in a cluster (-Ei), shortened (--in-pl) or after
    the files. The value of -e, -f and -l is no option."""
    i = 0
    while i < len(args) and args[i] != "--":
        arg = args[i]
        i += 1
        if arg.startswith("--"):
            option = arg.split("=")[0]
            if len(option) > 2 and "--in-place".startswith(option):
                return True
            i += arg in SED_LONG_WITH_VALUE
        elif arg.startswith("-"):
            for at, letter in enumerate(arg[1:], 1):
                if letter == "i":
                    return True
                if letter in "efl":
                    i += at == len(arg) - 1  # its value is the next word
                    break
    return False


def commands_run_by(name, args, op_before):
    """The commands that `sh -c`, `eval`, xargs and find -exec run."""
    script = shell_script(name, args)
    inner = list((parse(script) if script else None) or [])
    if name in FEEDERS:
        j = 0
        while j < len(args) and args[j].startswith("-") and len(args[j]) > 1:
            j += 2 if args[j] in FEEDERS[name] else 1
        inner.append(Simple(args[j:], op_before))
    elif name == "find":
        for at, word in enumerate(args):
            if word in FIND_EXEC:
                run = args[at + 1:]
                ends = [k for k, w in enumerate(run) if w in (";", "+")]
                inner.append(Simple(run[:ends[0]] if ends else run,
                                    op_before))
    return inner


def check_sed_in_place(simple):
    """rule-no-sed-in-place, also through xargs, find -exec, `sh -c` and
    `eval`: the permission check refuses the whole command with no reason."""
    words = real_command(simple.words)
    if not words:
        return None
    name, args = os.path.basename(words[0]), words[1:]
    for command in commands_run_by(name, args, simple.op_before):
        found = check_sed_in_place(command)
        if found:
            return found
    if name != "sed" or not edits_in_place(args):
        return None
    return refuse(
        "rule-no-sed-in-place",
        "`%s` edits in place with sed, which has no allow rule." %
        " ".join(words),
        "edits go through the Edit tool (Write for a whole file); if it "
        "edits nothing, leave it out and run the rest again.")


def bazel_command(simple):
    """Returns (command, arguments before `--`) of a bazel command line."""
    command, args = bazel_gate.command_parts(args_of(simple))
    if "--" in args:
        args = args[:args.index("--")]
    return command, args


def gated_bazel(simple):
    """Returns the logical Bazel command inside our Python wrapper, or None."""
    if name_of(simple) not in ("python", "python3"):
        return None
    args = args_of(simple)
    script = python_script(args)
    if not script or not names_tool(os.path.normpath(script), BAZEL_GATE):
        return None
    rest = args[args.index(script) + 1:]
    if rest and os.path.basename(rest[0]) in BAZELS:
        return Simple(rest, simple.op_before, simple.redirects)
    return Simple(["bazel"] + rest, simple.op_before, simple.redirects)


def is_bazel(simple):
    return name_of(simple) in BAZELS or gated_bazel(simple) is not None


def check_bazel_run_fast(simple):
    command, args = bazel_command(simple)
    if command is None:
        # None means ambiguous startup syntax or no bazel_gate: decide
        # refuses an unwrapped call for either; a wrapped call reaches
        # bazel_gate.py, which denies ambiguous syntax and cannot start when
        # its imports fail. For the no-bazel-run-fast rule's diagnostic
        # only, flag a possible run before `--` rather than guessing startup
        # arities or letting the call through.
        words = args_of(simple)
        if "--" in words:
            words = words[:words.index("--")]
        if "run" in words:
            command, args = "run", words[words.index("run") + 1:]
    fast = "--config=fast" in args or any(
        a == "--config" and b == "fast" for a, b in zip(args, args[1:]))
    if command != "run" or not fast:
        return None
    return refuse(
        "rule-no-bazel-run-fast",
        "`bazel run --config=fast` fails: `fast` is a test-only config "
        "(`test:fast` in .bazelrc), so `run` does not know it.",
        "drop `--config=fast` from `bazel run`; to pass it to a tool, put it "
        "after `--`, as in `--bazel_flag=--config=fast`.")


def check_main_checkout(cwd, main, lane):
    where = lane or "~/Sources/dircachefs/lanes/lane-N"
    return refuse(
        "rule-cd-into-lane",
        "a Bazel command in the main checkout (%s) starts or uses russ's "
        "server there and builds the wrong tree." % cwd,
        "`cd %s && bazel ...` (a `cd` into your lane in every command)." %
        where)


def git_parts(simple, cwd):
    """Returns (subcommand, arguments, directory) of a git command line."""
    args = args_of(simple)
    directory = cwd
    i = 0
    while i < len(args) and args[i].startswith("-"):
        if args[i] == "-C" and i + 1 < len(args):
            path = args[i + 1]
            if os.path.isabs(path):
                directory = os.path.normpath(path)
            elif directory is not None:
                directory = os.path.normpath(os.path.join(directory, path))
            i += 1
        elif args[i] == "-c":
            i += 1
        i += 1
    if i >= len(args):
        return None, [], directory
    return args[i], args[i + 1:], directory


def check_reset_hard(simple, cwd, earlier, tree_is_dirty):
    subcommand, args, directory = git_parts(simple, cwd)
    if subcommand != "reset" or "--hard" not in args or directory is None:
        return None
    for before in earlier:
        if name_of(before) == "git" and git_parts(before, cwd)[0] in (
                GIT_CLEANERS):
            return None
    if not tree_is_dirty(directory):
        return None
    return refuse(
        "rule-no-reset-hard-dirty",
        "`git reset --hard` in %s would discard uncommitted changes." %
        directory,
        "commit them or `git stash` first (then `git reset --hard` is "
        "allowed).")


# git commit's options that take the next word as their value (git-commit(1));
# -S and -u take one only in the same word.
COMMIT_SHORT_WITH_VALUE = "CcFmt"
COMMIT_LONG_WITH_VALUE = {
    "--author", "--cleanup", "--date", "--file", "--fixup", "--message",
    "--pathspec-from-file", "--reedit-message", "--reuse-message", "--squash",
    "--template", "--trailer",
}


def skips_commit_hook(subcommand, args):
    """Whether the arguments of `git commit` or `git merge` hold --no-verify,
    also shortened as far as git allows (--no-veri), or commit's -n, also in
    a cluster (-an); merge's -n is --no-stat."""
    i = 0
    while i < len(args) and args[i] != "--":
        arg = args[i]
        i += 1
        if arg.startswith("--"):
            if arg.startswith("--no-veri") and "--no-verify".startswith(arg):
                return True
            i += arg in COMMIT_LONG_WITH_VALUE
        elif arg.startswith("-"):
            for at, letter in enumerate(arg[1:], 1):
                if letter == "n" and subcommand == "commit":
                    return True
                if letter in COMMIT_SHORT_WITH_VALUE:
                    i += at == len(arg) - 1  # its value is the next word
                    break
                if letter in "Su":
                    break  # the rest of the word is its value
    return False


def check_commit_no_verify(simple):
    """rule-no-commit-no-verify, also through `sh -c`, `eval` and xargs."""
    words = real_command(simple.words)
    if not words:
        return None
    name = os.path.basename(words[0])
    for command in commands_run_by(name, words[1:], simple.op_before):
        found = check_commit_no_verify(command)
        if found:
            return found
    if name != "git":
        return None
    subcommand, args, _ = git_parts(Simple(words, simple.op_before), None)
    if subcommand not in ("commit", "merge") or not skips_commit_hook(
            subcommand, args):
        return None
    return refuse(
        "rule-no-commit-no-verify",
        "`git %s` here skips the commit-msg hook, whose check the "
        "history gate runs again on the message." % subcommand,
        "run it without --no-verify (or -n) and change the message to what "
        "the hook asks for; a hook that is wrong or broken goes to "
        "Mechanization.")


def stash_action(words):
    """What a command line does to git's stash: (action, its arguments), or
    (None, []) if it is no `git stash`."""
    if not words or os.path.basename(words[0]) != "git":
        return None, []
    subcommand, args, _ = git_parts(Simple(words, ""), None)
    if subcommand != "stash":
        return None, []
    if not args or args[0].startswith("-"):
        return "push", args  # `git stash -u` is `git stash push -u`
    return args[0], args[1:]


def check_name_the_stash(simples):
    """rule-name-the-stash, also inside `sh -c` and `eval`. After a stash
    that failed, or one that found nothing to save (which exits 0, so `&&`
    goes on too), stash@{0} is an older entry."""
    pushed = False
    for simple in simples:
        words = real_command(simple.words)
        if words:
            found = check_name_the_stash(commands_run_by(
                os.path.basename(words[0]), words[1:], simple.op_before))
            if found:
                return found
        action, args = stash_action(words)
        pushed = pushed or action in ("push", "save")
        if action not in ("drop", "pop"):
            continue
        named = any(not arg.startswith("-") for arg in args)
        if named and not pushed:
            continue
        return refuse(
            "rule-name-the-stash",
            "`git stash %s` here takes whatever entry is the newest, which "
            "is an older one if the stash before it failed or had nothing "
            "to save." % action,
            "run `git stash list` as a command of its own after the stash, "
            "then `git stash %s stash@{N}` with the entry it shows." % action)
    return None


def pipefail_after_set(words, pipefail):
    """Whether pipefail is on after a `set` command (`set -o`, `set +o`)."""
    for before, word in zip(words, words[1:]):
        if word == "pipefail" and before[:1] in "-+" and before[-1:] == "o":
            pipefail = before[0] == "-"
    return pipefail


def and_follows(following):
    """Whether an `&&` joins the first command after the pipeline's chain."""
    for simple in following:
        if simple.op_before in (";", "&"):
            return False
        if simple.op_before == "&&":
            return True
    return False


def check_pipe_bazel(pipeline, following, pipefail_before):
    bazel = [s for s in pipeline[:-1] if is_bazel(s)]
    pager = [s for s in pipeline[1:] if name_of(s) in PAGERS]
    if not bazel or not pager or pipefail_before:
        return None
    if not and_follows(following):
        return None
    return refuse(
        "rule-no-pipe-bazel",
        "`bazel ... | %s` in an `&&` chain hides Bazel's exit status behind "
        "the pager's, so `&& git commit` runs when the tests fail." %
        name_of(pager[0]),
        "drop the pipe (lanes run `--config=agent`), redirect to a file and "
        "read it in a separate command, or `set -o pipefail` first.")


def shell_script(name, args):
    """Returns the script text of `sh -c` and the like, or of `eval`."""
    if name == "eval":
        return " ".join(args)
    if name in SHELLS:
        for i, arg in enumerate(args[:-1]):
            if arg.startswith("-") and not arg.startswith("--") and (
                    "c" in arg):
                return args[i + 1]
    return None


# A test file or binary by its name: x_test, x_test.py, x_test.sh.
TEST_FILE = re.compile(r"_test(\.py|\.sh)?$")
PYTHON = re.compile(r"python[0-9.]*$")
TEST_RUNNERS = ("pytest", "py.test")
RUNNER_MODULES = ("unittest", "pytest")


def python_module(args):
    """The module of `python -m MODULE`, or None when the command runs a
    script, code or nothing."""
    i = 0
    while i < len(args):
        arg = args[i]
        if arg == "-m":
            return args[i + 1] if i + 1 < len(args) else None
        if arg.startswith("-m"):
            return arg[2:]
        if arg in PYTHON_VALUE_OPTIONS:
            i += 2
            continue
        if not arg.startswith("-") or arg.startswith("-c"):
            return None
        i += 1
    return None


def direct_test(name, command, args):
    """What a command runs as a test outside Bazel, or None: a Python
    script, shell script or program whose name ends in _test (with .py or
    .sh), pytest, or `python -m unittest|pytest|..._test`."""
    if PYTHON.match(name):
        script = python_script(args)
        module = python_module(args)
        if script and TEST_FILE.search(script):
            return script
        if module and (module.split(".")[0] in RUNNER_MODULES
                       or TEST_FILE.search(module)):
            return "-m " + module
    elif name in SHELLS:
        script = next((a for a in args if not a.startswith("-")), None)
        if script and TEST_FILE.search(script):
            return script
    elif name in TEST_RUNNERS:
        return name
    elif "/" in command and TEST_FILE.search(command):
        return command
    return None


def check_direct_test(simple):
    """rule-no-direct-test-run: a test run outside Bazel (F796, Main's
    ruling of 2026-11-07: api_credit_test, run directly with the real HOME,
    wrote the real credit ledger). `sh -c` and `eval` scripts are checked as
    commands."""
    i = command_index(simple.words)
    if i is None:
        return None
    name, command, args = (os.path.basename(simple.words[i]),
                           simple.words[i], simple.words[i + 1:])
    script = shell_script(name, args)
    for inner in (parse(script) if script else None) or []:
        found = check_direct_test(inner)
        if found:
            return found
    test = None if script is not None else direct_test(name, command, args)
    if test is None:
        return None
    return refuse(
        "rule-no-direct-test-run",
        "`%s` runs the test %s outside Bazel, with whatever environment the "
        "shell has (a test that omits a path flag then writes the real "
        "home)." % (name, test),
        "run it through Bazel: `python3 -I %s bazel test //pkg:target` "
        "(add --test_output=errors; to keep the log, redirect it to "
        ".review/NAME.log)." % BAZEL_GATE)


CONTRACT_BROKEN = ("bash_guard: hook input unreadable: the harness's "
                   "PreToolUse contract changed; see "
                   "tools/agents/bash_guard.py main\n")


NO_TOOL_NAME = ("bash_guard: refused, the hook input has no tool_name "
                "string: the harness's PreToolUse contract changed; see "
                "tools/agents/bash_guard.py decide\n")
NO_COMMAND = ("bash_guard: refused, a Bash or Monitor call has no command "
              "string: the harness's PreToolUse contract changed; see "
              "tools/agents/bash_guard.py decide\n")

# Tools whose input is a shell command: Monitor runs one in the background
# and takes the same permission rules as Bash (the tools reference,
# https://code.claude.com/docs/en/tools-reference, "Monitor").
COMMAND_TOOLS = ("Bash", "Monitor")


def decide(hook, project_dir, home, tree_is_dirty, procs=None):
    """Returns the Refusals for a PreToolUse hook input (empty to allow)."""
    tool_name = hook.get("tool_name")
    if not isinstance(tool_name, str):
        # The hook is registered for Bash and Monitor only, so a call with
        # no tool name means the harness renamed the key (F813).
        return [Refusal("hook-contract", NO_TOOL_NAME.rstrip("\n"))]
    if tool_name not in COMMAND_TOOLS:
        return []
    tool_input = hook.get("tool_input")
    if not isinstance(tool_input, dict):
        tool_input = {}
    command = tool_input.get("command")
    if tool_name == "Monitor" and "command" not in tool_input and (
            "ws" in tool_input):
        # A WebSocket watch takes `ws` in place of `command`: no shell runs
        # (the tools reference, "Monitor").
        return []
    if not isinstance(command, str):
        # A shell tool call with no command: the harness changed its
        # PreToolUse contract (F813), so refuse rather than allow.
        return [Refusal("hook-contract", NO_COMMAND.rstrip("\n"))]
    simples = parse(command)
    if simples is None:
        return []

    cwd = hook.get("cwd") if isinstance(hook.get("cwd"), str) else None
    main = lane = None
    lane_agent = False
    if project_dir:
        main, lane = lane_of_project(project_dir)
        lane_agent = lane is not None or bool(hook.get("agent_id"))

    refusals = [check_name_the_stash(simples)]
    pipeline = []
    pipefail = pipefail_before = False
    for index, simple in enumerate(simples):
        name = name_of(simple)
        if simple.op_before in PIPES:
            pipeline.append(simple)
        else:
            if len(pipeline) > 1:
                refusals.append(check_pipe_bazel(pipeline, simples[index:],
                                                 pipefail_before))
            pipeline = [simple]
            pipefail_before = pipefail
        if name == "set":
            pipefail = pipefail_after_set(simple.words, pipefail)
        refusals.append(check_direct_test(simple))
        refusals.append(check_kill(simple, procs, project_dir))
        refusals.append(check_sed_in_place(simple))
        refusals.append(check_commit_no_verify(simple))
        if name == "cd":
            cwd = resolve_cd(simple, cwd, home)
        elif name in ("pkill", "pgrep"):
            refusals.append(check_pgrep(simple, command))
        elif is_bazel(simple):
            wrapped = gated_bazel(simple)
            logical = wrapped or simple
            # --config=remote needs the wrapper too: its disk check is for
            # every command that may run an action.
            if (wrapped is None and bazel_command(simple)[0]
                    not in bazel_gate.NO_ACTION):
                note, fix = "", "use `python3 -I %s bazel ...`." % BAZEL_GATE
                if BAZEL_GATE_FAILURE:
                    note = (" (bazel_gate did not import: %s)"
                            % BAZEL_GATE_FAILURE)
                    fix = ("repair the module that did not import first, "
                           "then " + fix)
                refusals.append(refuse(
                    "rule-parallelism-and-budget",
                    "heavy or unrecognized Bazel invocation outside the "
                    "wrapper." + note, fix))
            refusals.append(check_bazel_run_fast(logical))
            if lane_agent and cwd is not None and in_main_checkout(cwd, main):
                refusals.append(check_main_checkout(cwd, main, lane))
        elif name == "git":
            refusals.append(
                check_reset_hard(simple, cwd, simples[:index],
                                 tree_is_dirty))
    if len(pipeline) > 1:
        refusals.append(check_pipe_bazel(pipeline, [], pipefail_before))
    return [r for r in refusals if r]


def git_tree_is_dirty(path):
    """Whether `git reset --hard` in path would discard tracked changes."""
    try:
        done = subprocess.run(
            ["git", "--no-optional-locks", "-C", path, "status",
             "--porcelain", "--untracked-files=no"],
            capture_output=True, text=True, check=False)
    except OSError:
        return False
    return done.returncode == 0 and bool(done.stdout.strip())


# What kill and pkill commands are answered with, as context to the agent.
KILL_REMINDER = ("Stop a process only by its exact, checked PID (AGENTS.md, "
                 "\"Kill only your own processes\").")

# Python options that take a separate value argument, so the value is not
# the script (python(1): -W, -X, --check-hash-based-pycs).
PYTHON_VALUE_OPTIONS = ("-W", "-X", "--check-hash-based-pycs")


def python_script(args):
    """The script of a python command: the first argument past the
    interpreter options and their values, or None for -c/-m, which run code
    or a module and have no script (bash_guard_test.py: Python option values
    before the script, and the script/argument boundary)."""
    i = 0
    while i < len(args):
        arg = args[i]
        if arg == "--":
            i += 1
            return args[i] if i < len(args) else None
        if arg in PYTHON_VALUE_OPTIONS:
            i += 2  # the option and its value
            continue
        if arg.startswith(PYTHON_VALUE_OPTIONS):
            i += 1  # the value joined to the option, such as -Wignore
            continue
        if arg.startswith(("-c", "-m")):
            return None  # code or a module name, not a script
        if arg.startswith("-"):
            i += 1  # an option with no value
            continue
        return arg
    return None


def names_tool(script, relative):
    """Whether script names the tool at relative, with or without a leading
    path."""
    return script == relative or script.endswith("/" + relative)


def kill_reminder(hook):
    """KILL_REMINDER for a command that runs kill or pkill, else "". Only a
    command counts, not a mention in echo or message text."""
    if hook.get("tool_name") not in COMMAND_TOOLS:
        return ""
    tool_input = hook.get("tool_input")
    command = (tool_input.get("command")
               if isinstance(tool_input, dict) else None)
    if not isinstance(command, str):
        return ""
    for simple in parse(command) or []:
        if name_of(simple) in ("kill", "pkill"):
            return KILL_REMINDER
    return ""


def main(stdin, stderr, environ, stdout=None):
    """Runs the hook; 2 refuses the call, 0 allows it. Anything that goes
    wrong refuses (F813): unreadable input means the harness changed its
    PreToolUse contract, and a guard that then allowed would leave every
    rule silently off. The cost, every Bash call blocked until it is
    fixed, is loud, and the Edit tool is not behind this guard."""
    try:
        hook = json.load(stdin)
    except Exception:  # unreadable: bad JSON, RecursionError, MemoryError
        hook = None
    if not isinstance(hook, dict):
        stderr.write(CONTRACT_BROKEN)
        return 2
    try:
        return decide_and_report(hook, stderr, environ, stdout)
    except Exception as error:  # fail closed: see above
        stderr.write("bash_guard: refused, the guard failed with %s: %s; "
                     "see tools/agents/bash_guard.py main\n"
                     % (type(error).__name__, error))
        return 2


def decide_and_report(hook, stderr, environ, stdout):
    """main() for a hook input that is a JSON object."""
    procs = Procs()
    refusals = decide(hook, environ.get("CLAUDE_PROJECT_DIR"),
                      environ.get("HOME", ""), git_tree_is_dirty, procs)
    for refusal in refusals:
        stderr.write(refusal.message + "\n")
    if not refusals:
        context = "\n\n".join(
            part for part in (kill_reminder(hook), "\n".join(procs.notes))
            if part)
        if context:
            # Claude Code hooks: PreToolUse decision control, additionalContext.
            # https://code.claude.com/docs/en/hooks#pretooluse-decision-control
            json.dump({"hookSpecificOutput": {
                "hookEventName": "PreToolUse", "additionalContext": context}},
                stdout if stdout is not None else sys.stdout)
    return 2 if refusals else 0


if __name__ == "__main__":
    sys.exit(main(sys.stdin, sys.stderr, os.environ))
