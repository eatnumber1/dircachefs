# SPDX-License-Identifier: MIT
"""F1000: times the two turn-log readers on the real logs, read in full and
from saved offsets (an empty cache, then a warm one). Run from a lane:
python3 -I docs/plan/notes/f1000-turn-log-offsets/measure_reads.py CACHE
with CACHE a new, empty directory outside ~/.cache/dcfs-dashboard.
It lives outside tools/agents, so it puts that directory on sys.path to
import admission."""

import argparse
import datetime
import glob
import os
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                "..", "..", "..", "..", "tools", "agents"))

import admission  # noqa: E402


def readers(sessions, pools, now, cache):
    """What measure reads of the turn logs, through `cache` or in full."""
    return (admission.turn_logs(sessions, pools, now, cache_dir=cache),
            admission.funding.read_episodes(
                sessions, lambda model: admission.pools_of(model, pools),
                now - admission.MEASURE_SPAN, now, cache_dir=cache))


def timed(label, sessions, pools, now, cache):
    """Runs the readers once and prints the seconds they took."""
    began = time.monotonic()
    result = readers(sessions, pools, now, cache)
    print("%s: %.2f s" % (label, time.monotonic() - began))
    return result


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("cache", help="a new, empty directory for the cache")
    cache = parser.parse_args(argv).cache
    sessions = os.path.expanduser("~/.cache/dcfs")
    pools = admission.read_pools(admission.DEFAULT_POOLS)
    now = datetime.datetime.now(datetime.timezone.utc)
    logs = glob.glob(os.path.join(sessions, "*.session.json.turns.jsonl"))
    print("turn logs: %d, %.0f MB" % (
        len(logs), sum(os.path.getsize(log) for log in logs) / 1e6))
    full = timed("full read", sessions, pools, now, None)
    cold = timed("empty cache", sessions, pools, now, cache)
    warm = timed("warm cache", sessions, pools, now, cache)
    print("empty cache equals full read: %s" % (cold == full))
    print("warm cache equals full read: %s" % (warm == full))
    print("cache: %.1f MB" % (sum(
        os.path.getsize(path) for path in
        glob.glob(os.path.join(cache, "*"))) / 1e6))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
