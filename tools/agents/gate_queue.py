# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The order in which bazel_gate.py's claims reach admission.

A claim takes a ticket and calls for admission when no live ticket of its
class is below its own; a land holds `lands-waiting` shared until it is
admitted, and any other claim takes it exclusive at the head of its queue
first. A ticket is a file whose owner holds an exclusive flock on it; the
kernel drops the lock with the process (flock(2)), and a waiter blocks on the
nearest live ticket below its own, so nothing polls. The design, its model
(formal/gate_order.tla) and its limits are in tools/agents/README.md, "The
queue in front of admission".
https://man7.org/linux/man-pages/man2/flock.2.html
"""

import contextlib
import fcntl
import os

LANDS_WAITING = "lands-waiting"
COUNTER_LOCK = "counter.lock"


def _ticket(queue):
    """Creates the next ticket of `queue` (a directory), held exclusive:
    one more than the highest name there (the files are all the state, so a
    kill leaves nothing half written)."""
    os.makedirs(queue, exist_ok=True)
    with open(os.path.join(queue, COUNTER_LOCK), "a",
              encoding="utf-8") as counter:
        fcntl.flock(counter.fileno(), fcntl.LOCK_EX)
        names = [int(name) for name in os.listdir(queue) if name.isdigit()]
        number = max(names) + 1 if names else 0
        # Created and locked before the counter lock goes, so that a claim
        # that scans the directory sees the ticket live.
        ticket = open(os.path.join(queue, "%012d" % number), "a",
                      encoding="utf-8")
        try:
            fcntl.flock(ticket.fileno(), fcntl.LOCK_EX)
        except BaseException:
            # The flock raised (ENOLCK, or a signal handler that raises: PEP
            # 475 retries the call otherwise, bazel_gate.py cancels this
            # way). Not locked: no claim owns the file, and none may find it
            # live.
            ticket.close()
            with contextlib.suppress(FileNotFoundError):
                os.unlink(ticket.name)
            raise
    return ticket


def _wait_for_turn(queue, mine, flock):
    """Returns once no live ticket of `queue` is below `mine`."""
    while True:
        live = []
        for entry in sorted(os.listdir(queue)):
            if not entry.isdigit() or entry >= mine:
                continue
            try:
                before = open(os.path.join(queue, entry), "rb")
            except FileNotFoundError:
                continue  # its owner ended since the listing
            try:
                fcntl.flock(before.fileno(), fcntl.LOCK_SH | fcntl.LOCK_NB)
            except BlockingIOError:
                live.append(before)
                continue
            # Its owner is gone: remove the file while holding its lock (a
            # claim that found it first, or the owner, has removed it
            # already).
            with contextlib.suppress(FileNotFoundError):
                os.unlink(os.path.join(queue, entry))
            before.close()
        if not live:
            return
        try:
            # The nearest one: when it ends, scan again.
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
        stack.callback(os.unlink, ticket.name)
        _wait_for_turn(queue, os.path.basename(ticket.name), flock)
        if not land:
            # No land waits now, or this blocks until none does.
            flock(waiting.fileno(), fcntl.LOCK_EX)
            fcntl.flock(waiting.fileno(), fcntl.LOCK_UN)
        yield

