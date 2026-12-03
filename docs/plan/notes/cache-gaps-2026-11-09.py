# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Cache-write share of each assistant message against the idle gap before it.

    python3 -I cache-gaps-2026-11-09.py [GLOB ...]

Reads Claude Code transcripts (default ~/.claude/projects/*lanes*/*.jsonl).
One sample per assistant message, counted once by message id. The gap is the
time since the previous assistant message of the same file: the end of the
last turn. Other lines are ignored, because a queue-operation line stamps the
arrival of the message that resumes a session and would hide the idle time.
The note cache-gaps-2026-11-09.md explains the result.
"""

import collections
import datetime
import glob
import json
import os
import sys

BINS = [(0, 60), (60, 300), (300, 900), (900, 3600), (3600, 4 * 3600),
        (4 * 3600, 12 * 3600), (12 * 3600, 10 ** 9)]


def stamp(text):
    return datetime.datetime.fromisoformat(text.replace("Z", "+00:00"))


def samples(path):
    """(gap seconds, tokens written, tokens read) per assistant message."""
    last = None
    seen = set()
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            try:
                entry = json.loads(line)
            except ValueError:
                continue
            message = entry.get("message")
            if (entry.get("type") != "assistant" or not entry.get("timestamp")
                    or not isinstance(message, dict)
                    or not message.get("usage")):
                continue
            when = stamp(entry["timestamp"])
            ident = message.get("id") or entry.get("uuid")
            usage = message["usage"]
            written = usage.get("cache_creation_input_tokens") or 0
            read = usage.get("cache_read_input_tokens") or 0
            if ident not in seen:
                seen.add(ident)
                if last is not None and written + read > 0:
                    yield (when - last).total_seconds(), written, read
            last = when


def main(argv):
    patterns = argv or [os.path.expanduser(
        "~/.claude/projects/*lanes*/*.jsonl")]
    paths = [p for pattern in patterns for p in glob.glob(pattern)]
    totals = collections.defaultdict(lambda: [0, 0, 0])
    for path in paths:
        for gap, written, read in samples(path):
            for low, high in BINS:
                if low <= gap < high:
                    row = totals[(low, high)]
                    row[0] += 1
                    row[1] += written
                    row[2] += read
    print("files", len(paths), "messages",
          sum(row[0] for row in totals.values()))
    print("%-16s %7s %14s %14s %8s" % ("gap", "n", "written", "read",
                                       "write%"))
    for key in BINS:
        count, written, read = totals[key]
        if count:
            print("%-16s %7d %14d %14d %7.1f%%" % (
                "%d-%d s" % key, count, written, read,
                100.0 * written / (written + read)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
