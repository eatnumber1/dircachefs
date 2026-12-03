# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""An inbox: a directory of messages, one file each, and the drainer's lock.

The part of a coordinator's inbox (foreman_session.py) that Main's inbox
(wake_orchestrator.py, F972) uses as well, so both run one copy. For an inbox
at BASE the files are:
  BASE.inbox/     the messages, named by a 20-digit counter
  BASE.seq        the counter; BASE.seq.lock, the senders' flock on it
  BASE.lock       the drainer's lock, flock(2)
  BASE.drain.log  the drainer's standard output and error
A message is written unnamed and linked in under the next name, so the link
is the delivery and the names sort in the order queued
(formal/README-foreman-inbox.md, answer 7; formal/main_inbox.tla). Of the
other modules here it imports only liveness_scan, which imports none of
them, so each of them can import it.
"""

import ctypes
import fcntl
import os
import re
import struct
import sys

# python3 -I leaves the script's directory off sys.path:
# https://docs.python.org/3/using/cmdline.html#cmdoption-I
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import liveness_scan  # noqa: E402

# A message's name: the counter's value in decimal, zero-padded to the 20
# digits of 2^64 - 1, so that names sort as numbers
# (formal/README-foreman-inbox.md, answer 7).
NAME = re.compile(r"[0-9]{20}")
# Main's inbox, BASE = DIRECTORY/MAIN in the wake log's directory
# (wake_orchestrator.py; dashboard_lanes.py sweeps it).
MAIN = "main"
# The variables that are the sender's own and that no drainer it starts
# keeps: a send the scan made carries SUPPRESS, and the drainer must scan;
# the sender's job, turn reservation and origins are its own, not the
# drained turns' (foreman_session.start_drainer and main_inbox.send start
# their drainers without them).
SENDER_ONLY = (liveness_scan.SUPPRESS, "DCFS_JOB", "DCFS_TURN_RESERVATION",
               "DCFS_TURN_ORIGINS")
# The tag of a message an ended reader was given and may not have acted on
# (formal/README-foreman-inbox.md, answer 6): a drainer's turn prompt
# (foreman_session.prompt_of) and the live reader (tell.py --hook) both tag
# with it.
MAY_REPEAT = ("may repeat one you already read; if you acted on it, do not "
              "act again")
# include/uapi/linux/inotify.h (Linux v6.8): a name linked into a directory
# (linkat) is IN_CREATE, one renamed into it IN_MOVED_TO; IN_CLOEXEC is
# O_CLOEXEC.
IN_MOVED_TO = 0x00000080
IN_CREATE = 0x00000100
IN_CLOEXEC = os.O_CLOEXEC
# struct inotify_event (man 7 inotify): wd, mask, cookie, len, then len bytes
# of name, NUL-padded. A read returns whole events, as many as fit; "a buffer
# of size sizeof(struct inotify_event) + NAME_MAX + 1 will be sufficient to
# read at least one event", and this one holds 64 such.
INOTIFY_EVENT = struct.Struct("iIII")
INOTIFY_READ_SIZE = 64 * (INOTIFY_EVENT.size + 255 + 1)
# man 3 dlopen: a NULL filename's handle searches "the main program, followed
# by all shared objects loaded at program startup", the C library among them;
# use_errno keeps errno (the ctypes docs, "Loading shared libraries").
LIBC = ctypes.CDLL(None, use_errno=True)


class Paths:
    """The files of the inbox at `base`, made absolute."""

    def __init__(self, base):
        base = os.path.abspath(base)
        self.inbox = base + ".inbox"
        self.counter = base + ".seq"
        self.seq_lock = base + ".seq.lock"
        self.lock = base + ".lock"
        self.drain_log = base + ".drain.log"


def fsync_directory(path):
    fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def write_durably(path, text):
    """Replaces `path` by `text`: a temporary file, fsynced and renamed over
    it, and the directory fsynced. Its one writer holds the lock of the file
    (the counter's or the session lock), so the temporary name is its own."""
    with open(path + ".tmp", "w", encoding="utf-8") as f:
        f.write(text)
        f.flush()
        os.fsync(f.fileno())
    os.replace(path + ".tmp", path)
    fsync_directory(os.path.dirname(path))


def read_counter(paths):
    try:
        with open(paths.counter, encoding="utf-8") as f:
            return int(f.read())
    except FileNotFoundError:
        return 0


def link(paths, data, record=None):
    """Makes `data` (bytes) a file of the inbox under the next name (the
    foreman model's Begin, SeqLock, Claim, Store and Link); returns the name.
    `record(fd)`, when given, is called on the unnamed file before it is
    linked (foreman_session.py records the sender there). Raises OSError, or
    ValueError for a name given twice."""
    os.makedirs(paths.inbox, exist_ok=True)
    # An unnamed file (man 2 open, O_TMPFILE): a call that dies before the
    # link leaves nothing to clean.
    unnamed = os.open(paths.inbox, os.O_TMPFILE | os.O_WRONLY, 0o600)
    try:
        with open(unnamed, "wb", closefd=False) as f:
            f.write(data)
        if record is not None:
            record(unnamed)
        os.fsync(unnamed)
        # Only sends take the sequence lock, each for a claim, a store and a
        # link that wait on no lock or process
        # (formal/README-foreman-inbox.md, "Decisions").
        sequence = os.open(paths.seq_lock, os.O_RDWR | os.O_CREAT, 0o600)
        try:
            fcntl.flock(sequence, fcntl.LOCK_EX)
            name = f"{read_counter(paths) + 1:020d}"
            # The counter is stored before the link: a send that dies between
            # them leaves a gap, never a name given twice.
            write_durably(paths.counter, name + "\n")
            inbox = os.open(paths.inbox, os.O_RDONLY | os.O_DIRECTORY)
            try:
                # A dst_dir_fd makes os.link call linkat(2), and
                # follow_symlinks=True passes AT_SYMLINK_FOLLOW: the link of
                # an O_TMPFILE file through /proc/self/fd (man 2 open).
                os.link(f"/proc/self/fd/{unnamed}", name, dst_dir_fd=inbox,
                        follow_symlinks=True)
            except FileExistsError:
                raise ValueError(
                    f"inbox name {name} exists: a name given twice by the "
                    f"counter {paths.counter}, a bug; not retried") from None
            else:
                os.fsync(inbox)
            finally:
                os.close(inbox)
        finally:
            os.close(sequence)
    finally:
        os.close(unnamed)
    return name


def try_lock(paths):
    """The drainer's lock, flock(LOCK_EX | LOCK_NB): its descriptor, or None
    while a drainer (or a send about to start one) holds it."""
    fd = os.open(paths.lock, os.O_RDWR | os.O_CREAT, 0o600)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        os.close(fd)
        return None
    return fd


def waiting(paths):
    """Whether a message of the inbox waits. A stray file is no message."""
    try:
        return any(NAME.fullmatch(entry) for entry in os.listdir(paths.inbox))
    except FileNotFoundError:
        return False


def listing(paths, stray=None):
    """The names of the inbox's messages that may be read now, in order;
    `stray(entry)` is called for an entry that is no message name.

    os.listdir reads the directory with readdir(3), which may take several
    getdents64(2) calls for a backlog, and a name linked during the listing
    may or may not be in it (os.listdir: "If a file is removed from or added
    to the directory during the call of this function, whether a name for
    that file be included is unspecified"). Only the drainer deletes, so
    every name linked before the listing began is in it. The counter is read
    first: names up to it were linked before it was read (each is linked
    before the next is claimed, under the sequence lock), or are the one
    being linked; a name above it was claimed during the listing and waits
    for the next. So the batch is a prefix of the names in their order, the
    atomic listing of formal/README-foreman-inbox.md ("What it does not
    cover", readdir).
    """
    bound = read_counter(paths)
    try:
        entries = os.listdir(paths.inbox)
    except FileNotFoundError:
        return []
    names = []
    for entry in entries:
        if not NAME.fullmatch(entry):
            if stray is not None:
                stray(entry)
        elif int(entry) <= bound:
            names.append(entry)
    return sorted(names)


def remove(paths, names):
    """Deletes the messages `names`, once they are delivered."""
    for name in names:
        os.unlink(os.path.join(paths.inbox, name))
    fsync_directory(paths.inbox)


def event_names(data):
    """The names of the inotify events in `data`, one read's worth (man 7
    inotify)."""
    names, at = [], 0
    while at + INOTIFY_EVENT.size <= len(data):
        length = INOTIFY_EVENT.unpack_from(data, at)[3]
        at += INOTIFY_EVENT.size
        names.append(data[at:at + length].rstrip(b"\0"))
        at += length
    return names


def read_mark(path):
    """The names in the mark file `path`: those a reader gave and has not
    deleted (formal/README-foreman-inbox.md, answer 6)."""
    try:
        with open(path, encoding="utf-8") as f:
            return set(f.read().split())
    except FileNotFoundError:
        return set()


def read_message(paths, name):
    with open(os.path.join(paths.inbox, name), encoding="utf-8",
              errors="surrogateescape") as f:
        return f.read()


def message_block(key, repeated, text):
    """A message as a reader gives it: its id, the MAY_REPEAT tag when
    `repeated`, then its text."""
    return f"message {key}{' ' + MAY_REPEAT if repeated else ''}:\n{text}"
