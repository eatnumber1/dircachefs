# SPDX-License-Identifier: MIT
"""The order in which bazel_gate.py's claims reach admission.

formal/gate_order.tla models it; formal/README-gate-order.md says why.
Admission is an flock, and flock(2) does not order the callers that wait for
it, so a land's full claim could wait for hours while lighter claims won the
wake-up one after the other. A claim now takes a ticket first and calls for
admission only when it is the first live ticket of its class, so at most one
claim of a class waits for admission at a time and the order inside a class
is the order of the tickets.

A land (the pre-merge run) holds `lands-waiting` shared from its arrival until
it is admitted; any other claim takes it exclusive, at the head of its queue
and before it calls for admission, and lets go of it at once: it passes only
when no land waits. So a land waits for at most the claim that already called
for admission, and lands are served in the order of their tickets.

A ticket is a file whose owner holds an exclusive flock on it for as long as
it lives; the flock goes with the process (flock(2): the lock disappears on
the last close, SIGKILL included), so a ticket of a dead claim is one whose
lock can be taken, and is removed by whoever sees it. A claim waits for the
nearest live ticket before its own with a blocking shared flock on that file:
the kernel wakes it when the owner ends, nothing polls.
https://man7.org/linux/man-pages/man2/flock.2.html
"""

import contextlib
import fcntl
import os

LANDS_WAITING = "lands-waiting"
COUNTER = "counter"


def _ticket(queue):
    """Creates the next ticket of `queue` (a directory), held exclusive."""
    os.makedirs(queue, exist_ok=True)
    with open(os.path.join(queue, COUNTER), "a+", encoding="utf-8") as counter:
        fcntl.flock(counter.fileno(), fcntl.LOCK_EX)
        counter.seek(0)
        text = counter.read().strip()
        number = int(text) if text else 0
        counter.seek(0)
        counter.truncate()
        counter.write(str(number + 1))
        counter.flush()
        path = os.path.join(queue, "%012d" % number)
        # Created and locked before the counter lock goes, so that a claim
        # that scans the directory sees the ticket live.
        ticket = open(path, "a", encoding="utf-8")
        fcntl.flock(ticket.fileno(), fcntl.LOCK_EX)
    return ticket


def _wait_for_turn(queue, mine, flock):
    """Returns once no live ticket of `queue` is below `mine`."""
    while True:
        live = []
        for entry in sorted(os.listdir(queue)):
            if entry == COUNTER or entry >= mine:
                continue
            try:
                before = open(os.path.join(queue, entry), "a",
                              encoding="utf-8")
            except FileNotFoundError:
                continue
            try:
                fcntl.flock(before.fileno(), fcntl.LOCK_SH | fcntl.LOCK_NB)
            except BlockingIOError:
                live.append(before)
                continue
            # Its owner is gone: remove the file while holding its lock.
            with contextlib.suppress(FileNotFoundError):
                os.unlink(os.path.join(queue, entry))
            before.close()
        if not live:
            return
        try:
            # The nearest one: when it ends, scan again (a ticket in between
            # cannot appear: the numbers only grow).
            flock(live[-1].fileno(), fcntl.LOCK_SH)
        finally:
            for before in live:
                before.close()


@contextlib.contextmanager
def turn(directory, land, flock=fcntl.flock):
    """Holds a ticket until the caller leaves the block, which it enters when
    it may call for admission. `land`: the claim is a land's.
    `flock`: how the waits block (tests watch it)."""
    directory = os.fspath(directory)
    os.makedirs(directory, exist_ok=True)
    with contextlib.ExitStack() as stack:
        waiting = stack.enter_context(open(
            os.path.join(directory, LANDS_WAITING), "a", encoding="utf-8"))
        if land:
            # Held from the arrival to the end of the claim's admission.
            fcntl.flock(waiting.fileno(), fcntl.LOCK_SH)
            queue = os.path.join(directory, "queue-land")
        else:
            queue = os.path.join(directory, "queue")
        ticket = stack.enter_context(_ticket(queue))
        stack.callback(_remove, ticket.name)
        _wait_for_turn(queue, os.path.basename(ticket.name), flock)
        if not land:
            # No land waits now, or this blocks until none does.
            flock(waiting.fileno(), fcntl.LOCK_EX)
            fcntl.flock(waiting.fileno(), fcntl.LOCK_UN)
        yield


def _remove(path):
    with contextlib.suppress(FileNotFoundError):
        os.unlink(path)
