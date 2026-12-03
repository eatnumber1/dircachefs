# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Test helpers that attack a gate (plan step F797).

A gate is a function that admits or refuses: it returns a truthy value to
admit, a falsy one to refuse, or raises its own refusal type. The api-audit
of the API credit gates found gates that failed open in three ways: a
marker checked by its existence (a directory, a FIFO or a hard link passes),
a constant checked only against None (a wrong type passes), and a refusal
reason nobody handled (it fell through to an admission). A gate that
crashes with any other exception fails open too, because a crashing
PreToolUse hook lets the call through, so that counts as a failure here.

assert_fails_closed takes a state that is admitted and every mutation of it
the caller generates, and requires the gate to refuse each one that the
caller does not list as recognised. The generators (edge_values, file_states,
clock_steps) are deterministic: the same mutations in the same order.
"""

import datetime
import os
import pathlib
import shutil
import signal
import time

DAY = 86400
# A gate that opens a FIFO blocks for ever; a hung gate is a failure.
HANG_SECONDS = 2


class Hung(Exception):
    """The gate did not return within HANG_SECONDS."""


def on_alarm(_signum, _frame):
    raise Hung("no answer in %d seconds" % HANG_SECONDS)


def attempt(gate, refusal):
    """'admitted', 'refused' or 'raised ...' for one call of gate. Needs
    the main thread: it arms SIGALRM against a gate that blocks."""
    before = signal.signal(signal.SIGALRM, on_alarm)
    signal.setitimer(signal.ITIMER_REAL, HANG_SECONDS)
    try:
        result = gate()
    except Hung as error:
        return "hung (%s)" % error
    except refusal:
        return "refused"
    except Exception as error:
        return "raised %s(%s)" % (type(error).__name__, error)
    finally:
        signal.setitimer(signal.ITIMER_REAL, 0)
        signal.signal(signal.SIGALRM, before)
    return "admitted" if result else "refused"


def assert_fails_closed(test, gate, admit, mutations, recognised=(),
                        refusal=()):
    """Fail `test` unless `gate` refuses every mutation.

    `admit()` puts the state into one the gate admits; `mutations` is a
    list of (name, mutate) pairs, `mutate()` changing that state; `gate()`
    reads the state. A mutation named in `recognised` is one the gate
    explicitly accepts and must still admit. Any exception other than
    `refusal` (an exception type or a tuple of them; none by default) is a
    failure, not a refusal. Every failure is listed in one
    message, by mutation name."""
    admit()
    got = attempt(gate, refusal)
    if got != "admitted":
        test.fail("baseline: the gate does not admit the state it should "
                  "(%s)" % got)
    recognised = set(recognised)
    failures = []
    for name, mutate in mutations:
        admit()
        mutate()
        got = attempt(gate, refusal)
        if name in recognised:
            if got != "admitted":
                failures.append("%s: recognised, but the gate %s"
                                % (name, got))
        elif got != "refused":
            failures.append("%s: the gate %s instead of refusing"
                            % (name, got))
    if failures:
        test.fail("the gate fails open:\n  " + "\n  ".join(failures))


UNKNOWN_REASONS = ("", "unrecognised-reason", "CREDIT", " credit", None, 0)


def assert_reasons_handled(test, handler, reasons, known, refusal=()):
    """Fail `test` unless `handler` refuses every reason in `reasons` (the
    ones the gate emits) and every reason invented here that is not in
    `known`. `handler(reason)` returns truthy to admit; an exception that
    is not `refusal` is a failure. F798 applies it to the proxy's
    real handling of admissible's reasons."""
    failures = []
    for reason in tuple(reasons) + tuple(
            r for r in UNKNOWN_REASONS if r not in known):
        label = "unrecognised " if reason not in known else ""
        got = attempt(lambda reason=reason: handler(reason), refusal)
        if got != "refused":
            failures.append("%sreason %r: the handler %s"
                            % (label, reason, got))
    if failures:
        test.fail("a refusal reason falls through:\n  "
                  + "\n  ".join(failures))


def edge_values():
    """(name, value) pairs: the wrong types and the edges of a number or a
    string that a check against None alone admits."""
    return [
        ("None", None),
        ("True", True),
        ("False", False),
        ("0", 0),
        ("-1", -1),
        ("2**63", 2 ** 63),
        ("0.5", 0.5),
        ("nan", float("nan")),
        ("inf", float("inf")),
        ("empty string", ""),
        ("x", "x"),
        ("empty bytes", b""),
        ("empty list", []),
        ("empty dict", {}),
        ("object", object()),
    ]


def remove(path):
    """Whatever is at `path`, gone."""
    if os.path.isdir(path) and not os.path.islink(path):
        shutil.rmtree(path)
    elif os.path.lexists(path):
        os.unlink(path)


def file_states(write_good):
    """(name, apply) pairs: `apply(path)` puts the file state at `path`.
    `write_good(path)` writes the file the gate admits. Beside `path` it
    may leave files named `path` + '.target' or '.link'."""

    def fresh(path):
        remove(path)
        write_good(path)

    def missing(path):
        remove(path)

    def empty(path):
        fresh(path)
        pathlib.Path(path).write_bytes(b"")

    def directory(path):
        remove(path)
        os.mkdir(path)

    def symlink(path):
        remove(path + ".target")
        write_good(path + ".target")
        remove(path)
        os.symlink(path + ".target", path)

    def dangling(path):
        remove(path)
        os.symlink(path + ".nowhere", path)

    def hard_link(path):
        fresh(path)
        remove(path + ".link")
        os.link(path, path + ".link")

    def fifo(path):
        remove(path)
        os.mkfifo(path)

    def shifted(seconds):
        def apply(path):
            fresh(path)
            when = time.time() + seconds
            os.utime(path, (when, when))
        return apply

    def garbled(path):
        fresh(path)
        pathlib.Path(path).write_bytes(b"\xff\x00garbled\n")

    return [
        ("missing", missing),
        ("empty", empty),
        ("directory", directory),
        ("symlink", symlink),
        ("dangling symlink", dangling),
        ("hard link", hard_link),
        ("fifo", fifo),
        ("future mtime", shifted(DAY)),
        ("past mtime", shifted(-2 * DAY)),
        ("garbled", garbled),
    ]


def clock_steps(reading):
    """(name, time) pairs: the clock stepped both ways around `reading`, a
    datetime, by a second and by a day."""
    second = datetime.timedelta(seconds=1)
    day = datetime.timedelta(days=1)
    return [
        ("a day before", reading - day),
        ("one second before", reading - second),
        ("at the reading", reading),
        ("one second after", reading + second),
        ("a day after", reading + day),
    ]
