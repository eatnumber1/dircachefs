#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Print Claude Code's /usage panel as plain text (step 26.29).

Drives an interactive `claude` in a pseudo-terminal and prints the panel it
draws for /usage. The figures are approximate: they come from this machine's
local sessions only, not from the account.

The directory claude runs in must already be trusted by claude, so that no
trust dialog appears; the default is HOME, because foreman runs this tool from
lanes that claude has not been told to trust. Run it with a logged-in `claude`
on PATH (or named by `--claude`):

    python3 -I tools/agents/claude_usage.py

Readers serialize on ~/.cache/dcfs/claude-usage.lock. The panel deadline
starts when /usage is sent, after the lock and the prompt; the script exits 1
if the panel never completes, and normal cleanup kills and reaps claude before
releasing the lock.
An external SIGKILL skips that cleanup and releases the lock; child termination
on PTY hangup is unverified, including after a dashboard outer timeout (F120).
"""

import argparse
import fcntl
import os
import pty
import re
import select
import shutil
import signal
import sys
import time

# The first line of claude's question about an untrusted directory.
TRUST_DIALOG = "Quick safety check"
# The panel deadline, from the /usage command: it excludes the wait for
# another reader's lock and for claude's prompt.
DEADLINE = 60.0
# Cursor-forward moves, which become spaces.
CSI = re.compile(rb"\x1b\[(\d*)C")
# Cursor-position and cursor-column (ESC [ n G) moves, which become a space.
# Claude Code 2.1.309 spaces its panel with the column moves
# (testdata/claude_usage_2_1_309.txt); without them "Current session" reads
# "Currentsession".
CURSOR_POSITION = re.compile(rb"\x1b\[[\d;]*[HfG]")
ANSI = re.compile(
    rb"\x1b\[[0-?]*[ -/]*[@-~]|\x1b\][^\x07]*(\x07|\x1b\\)|\x1b[@-Z\\-_]"
    rb"|\x1b[()][0-9A-Za-z]"
)
# The input prompt glyph, U+276F (a heavy right-pointing angle quotation mark).
PROMPT_GLYPH = b"\xe2\x9d\xaf"
# The placeholder text of the empty input line.
PROMPT_PLACEHOLDER = b"Try"
PANEL_FOOTER = re.compile(r"What'?s\s*contributing")
# The panel's first reading. Claude Code 2.1.309 drew "Current session" first;
# after its panel changed (testdata/claude_usage_2_1_309_b.txt) it opens with a
# "Session" block of costs and has no such line, so the all-models week is the
# first reading. Both are the all-models panel's start; the session line wins
# when it is there, so that the old panel is kept whole. A single /usage run
# draws one layout.
PANEL_HEADER = re.compile(r"Current\s*session")
PANEL_WEEK_HEADER = re.compile(r"Current\s*week\s*\(all\s*models\)")


def read_for(fd, secs, buf):
    # 1.11: a bounded wait, the one kind of wait a pty allows. It has no event
    # for "the prompt is up" or "the panel has drawn", so the callers poll
    # their condition between these reads, up to a deadline. The 0.2 s select
    # only bounds each poll.
    end = time.time() + secs
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.2)
        if r:
            try:
                d = os.read(fd, 65536)
            except OSError:
                break
            if not d:
                break
            buf += d
    return buf


def prompt_seen(buf):
    return PROMPT_PLACEHOLDER in buf or PROMPT_GLYPH in buf


def panel_done(buf):
    # The footer ends the readings: the week's percentage and reset time come
    # before it in both layouts. What follows is a refresh, which in the
    # changed layout rewrites a reading in place (the reset by a minute,
    # F328); this reader cannot apply that, so it stops at the first footer
    # and reads the first draw. It ends the wait only after a header: the
    # footer's words can be on the screen before the panel (an earlier draw),
    # and ending the wait there loses a panel drawn a moment later. Spacing in
    # the raw bytes is cursor moves, so match on the cleaned text.
    return extract_panel(clean(buf)) is not None


def clean(buf):
    buf = CSI.sub(lambda m: b" " * int(m.group(1) or 1), buf)
    buf = CURSOR_POSITION.sub(b" ", buf)
    return ANSI.sub(b"", buf).decode("utf-8", "replace")


def extract_panel(text):
    """The panel's lines, whitespace collapsed; None if it is not in text."""
    footers = list(PANEL_FOOTER.finditer(text))
    headers = []
    for pattern in (PANEL_HEADER, PANEL_WEEK_HEADER):
        headers = [
            m
            for m in pattern.finditer(text)
            if footers and m.start() < footers[-1].start()
        ]
        if headers:
            break
    if not footers or not headers:
        return None
    panel = text[headers[-1].start() : footers[-1].start()]
    lines = [" ".join(line.split()) for line in panel.splitlines()]
    return "\n".join(line for line in lines if line)


def parse_args(argv):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "--cwd",
        default=os.environ.get("HOME") or os.path.expanduser("~"),
        help=(
            "the directory claude runs in; claude must already trust it, so "
            "that no trust dialog appears. foreman runs this tool from a "
            "lane, which claude has not been told to trust (default: HOME)"
        ),
    )
    parser.add_argument(
        "--claude",
        default="claude",
        help=(
            "the claude program, a path or a name looked up on PATH; a timer "
            "or a service has a minimal PATH (default: claude)"
        ),
    )
    return parser.parse_args(argv)


class ReaderOperations:
    """PTY and lock operations for one reader lifetime."""

    open = staticmethod(open)
    flock = staticmethod(fcntl.flock)
    fork = staticmethod(pty.fork)
    read_for = staticmethod(read_for)
    write = staticmethod(os.write)
    kill = staticmethod(os.kill)
    waitpid = staticmethod(os.waitpid)
    close = staticmethod(os.close)
    now = staticmethod(time.time)


def main(argv, environ=os.environ, operations=None):
    if operations is None:
        operations = ReaderOperations()
    args = parse_args(argv)
    # The child's exec failure would only show as a panel that never
    # appears, after the whole deadline.
    if shutil.which(args.claude) is None:
        sys.stderr.write(
            'claude_usage: claude not found (looked up as "%s")\n' % args.claude
        )
        return 1
    home = environ.get("HOME") or os.path.expanduser("~")
    lock = os.path.join(home, ".cache", "dcfs", "claude-usage.lock")
    try:
        os.makedirs(os.path.dirname(lock), exist_ok=True)
        # Python fcntl.flock docs: LOCK_EX waits for the other reader.
        # https://docs.python.org/3/library/fcntl.html#fcntl.flock
        # Keep the inode: unlinking it would let readers lock different files.
        with operations.open(lock, "a", encoding="utf-8") as guard:
            operations.flock(guard, fcntl.LOCK_EX)
            return read_panel(args, operations)
    except OSError as e:
        sys.stderr.write(f"claude_usage: {e}\n")
        return 1


def read_panel(args, operations):
    """Runs one CLI; the caller holds the usage lock until it is reaped."""
    start = operations.now()
    pid, fd = operations.fork()
    if pid == 0:
        os.chdir(args.cwd)
        os.execvp(args.claude, ["claude"])
    buf = b""
    try:
        # Wait for the input prompt, up to 20 s.
        while operations.now() < start + 20 and not prompt_seen(buf):
            buf = operations.read_for(fd, 0.5, buf)
        # The prompt can be drawn before claude reads input, and nothing
        # signals that it does; 1.0 s bounds that gap.
        buf = operations.read_for(fd, 1.0, buf)
        operations.write(fd, b"/usage\r")
        # The panel's own deadline counts from the command: a slow prompt
        # must not use up the time the panel needs.
        sent = operations.now()
        while operations.now() - sent < DEADLINE and not panel_done(buf):
            buf = operations.read_for(fd, 0.5, buf)
    finally:
        try:
            operations.kill(pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        try:
            operations.waitpid(pid, 0)
        finally:
            operations.close(fd)
    text = clean(buf)
    panel = extract_panel(text)
    if panel is None and TRUST_DIALOG in text:
        sys.stderr.write(
            f"claude_usage: claude does not trust {args.cwd} (it showed its "
            "trust dialog); run it there once and accept, or pass --cwd\n"
        )
        return 1
    if panel is None:
        # Say how long it waited and what the screen ended with: a panel drawn
        # slowly, or in a layout this tool does not know, is not "missing".
        waited = operations.now() - sent
        tail = " ".join(text[-300:].split())
        screen = f"the screen ended: {tail}" if tail else "nothing was drawn"
        if PANEL_HEADER.search(text) or PANEL_WEEK_HEADER.search(text):
            sys.stderr.write(
                f"claude_usage: usage panel incomplete after {waited:.0f} s: "
                "its header was drawn but no footer was drawn after its "
                "header, so claude drew it slowly or in a layout this tool "
                f"does not know ({screen})\n"
            )
        else:
            sys.stderr.write(
                f"claude_usage: usage panel not found after {waited:.0f} s: "
                f"no panel header was drawn ({screen})\n"
            )
        return 1
    print(panel)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
