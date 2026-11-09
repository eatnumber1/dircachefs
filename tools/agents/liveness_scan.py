#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The liveness scan: state predicates over files and processes.

Defined in docs/plan/notes/liveness-scan-2026-11-07.md; the tests are in
liveness_scan_test.py and the dedup is the model formal/liveness_scan.tla.

Usage: liveness_scan.py [--cache-dir DIR] [--dry-run]

foreman_session.py calls after_event after a send and at the end of each
drainer batch. A confirmed finding (second sighting in a row) is sent to
Lamport once; a P1 finding also kills the idle CLI. --dry-run prints the
findings as JSON and sends and kills nothing.
"""

import argparse
import collections
import ctypes
import fcntl
import hashlib
import json
import os
import re
import signal
import subprocess
import sys
import time

SUPPRESS = "DCFS_LIVENESS_SCAN"
LAMPORT = "foreman-11"
# How long a deferral (STATE.deferred) is a stated reason, not a stall: two
# of the 15-minute refresh-and-sweep cycles (tools/agents/README.md, the
# dashboard refresh and `sweep-deferred`) in which admission is asked again.
DEFERRED_GRACE = 30 * 60
CORBATO = "foreman-18"
BROOKS = "Brooks"
LEDGER = "liveness_scan.json"
LOG = "liveness_scan.log"
CONFIRM_AT = 2

NAME = re.compile(r"[0-9]{20}")
STATE_FILE = re.compile(r"(foreman-[0-9]+)\.session\.json")
CLI_NAMES = ("claude", "agy", "opencode")
# A bound on the tail read: the last JSON event and log line are within the
# last mebibyte of a file (a result line is a few KiB; no measurement kept).
TAIL_BYTES = 1 << 20

# `ticks` is the raw starttime of /proc/PID/stat: two reads of one process
# agree on it exactly, which the derived `start` (btime + ticks / CLK_TCK)
# need not.
Proc = collections.namedtuple("Proc", "pid ppid start argv cwd ticks",
                              defaults=("", 0))
Lock = collections.namedtuple("Lock", "holder waiters")
# `code` is the identity (code_identity) of main's files, "" when unknown.
MainInfo = collections.namedtuple("MainInfo", "script mtime code",
                                  defaults=("",))
Finding = collections.namedtuple(
    "Finding", "foreman predicate owner fingerprint evidence remedy")
Foreman = collections.namedtuple(
    "Foreman", "name state lane interactive unread last_event last_offset "
    "last_result last_log turns_mtime log_mtime unread_mtime deferred "
    "oldest_unread oldest_mtime codes")
CLAIM = re.compile(r"in flight|in the background|wake me|will wake",
                   re.IGNORECASE)


def mtime_of(path):
    try:
        return os.stat(path).st_mtime
    except OSError:
        return 0.0


def read_tail(path):
    """(offset of the tail's first byte, its lines) of a file."""
    try:
        with open(path, "rb") as f:
            size = f.seek(0, os.SEEK_END)
            start = max(0, size - TAIL_BYTES)
            f.seek(start)
            data = f.read()
    except OSError:
        return 0, []
    lines, offset = [], start
    for raw in data.split(b"\n"):
        lines.append((offset, raw.decode("utf-8", "replace")))
        offset += len(raw) + 1
    return start, lines


def last_json_event(path):
    """(type, byte offset, text of a result) of the last JSON object line
    of turns.jsonl."""
    for offset, line in reversed(read_tail(path)[1]):
        try:
            event = json.loads(line)
        except ValueError:
            continue
        if isinstance(event, dict):
            text = event.get("result")
            return (event.get("type"), offset,
                    text if isinstance(text, str) else "")
    return None, 0, ""


def last_line(path):
    for _, line in reversed(read_tail(path)[1]):
        if line.strip():
            return line
    return ""


LOGGED_CODE = re.compile(r"foreman_session: code: ([0-9a-f]{12}) (\d+) ")


def logged_code(path):
    """{pid: identity} the drainers logged when they last loaded ("code: ID
    PID SCRIPT", foreman_session.drain; a reload keeps the pid, execve)."""
    codes = {}
    for _, line in read_tail(path)[1]:
        match = LOGGED_CODE.match(line)
        if match:
            codes[int(match.group(2))] = match.group(1)
    return codes


def read_names(directory):
    try:
        return {n for n in os.listdir(directory) if NAME.fullmatch(n)}
    except OSError:
        return set()


def read_foreman(name, state):
    try:
        with open(state, encoding="utf-8") as f:
            data = json.load(f)
        interactive = data.get("mode") == "interactive"
        lane = os.path.realpath(data["lane"]) if data.get("lane") else ""
    except (OSError, ValueError, AttributeError):
        interactive, lane = False, ""
    try:
        with open(state + ".mark", encoding="utf-8") as f:
            marked = set(f.read().split())
    except OSError:
        marked = set()
    deferred = os.path.exists(state + ".deferred")
    unread = sorted(read_names(state + ".inbox") - marked)
    mtimes = {n: mtime_of(os.path.join(state + ".inbox", n)) for n in unread}
    unread_mtime = max(mtimes.values(), default=0.0)
    oldest = min(mtimes, key=lambda n: (mtimes[n], n), default="")
    event, offset, result = last_json_event(state + ".turns.jsonl")
    return Foreman(name, state, lane, interactive, unread, event, offset,
                   result, last_line(state + ".drain.log"),
                   mtime_of(state + ".turns.jsonl"),
                   mtime_of(state + ".drain.log"), unread_mtime, deferred,
                   oldest, mtimes.get(oldest, 0.0),
                   logged_code(state + ".drain.log"))


def read_foremen(cache_dir):
    """Every foreman-N.session.json of CACHE_DIR, sorted by name."""
    found = []
    for entry in sorted(os.listdir(cache_dir)):
        match = STATE_FILE.fullmatch(entry)
        if match:
            found.append(read_foreman(match.group(1),
                                      os.path.join(cache_dir, entry)))
    return found


def drainers_of(foreman, procs):
    """(proc, script path) of each drainer of FOREMAN's session."""
    found = []
    for proc in procs:
        if "--drain-fd" not in proc.argv or foreman.state not in proc.argv:
            continue
        at = proc.argv.index(foreman.state)
        if at > 0:
            found.append((proc, proc.argv[at - 1]))
    return found


def descendants(pid, procs):
    children = {}
    for proc in procs:
        children.setdefault(proc.ppid, []).append(proc)
    found, todo = [], [pid]
    while todo:
        for child in children.get(todo.pop(), []):
            if child not in found:
                found.append(child)
                todo.append(child.pid)
    return found


def is_cli(proc):
    return any(os.path.basename(a) in CLI_NAMES for a in proc.argv[:2])


def foreman_of(pid, procs, drainer_owner):
    """The foreman whose drainer is PID or an ancestor of it."""
    by_pid = {p.pid: p for p in procs}
    seen = set()
    while pid in by_pid and pid not in seen:
        if pid in drainer_owner:
            return drainer_owner[pid]
        seen.add(pid)
        pid = by_pid[pid].ppid
    return None


def held(foreman, drainers, procs):
    if not drainers or foreman.last_event != "result" or not foreman.unread:
        return None
    if foreman.unread_mtime > foreman.turns_mtime:
        return None  # arrived after the result: the drainer has yet to read
    clis = []
    for drainer, _ in drainers:
        clis += [p for p in descendants(drainer.pid, procs) if is_cli(p)]
    if not clis or any(descendants(c.pid, procs) for c in clis):
        return None
    remedy = None
    if len(clis) == 1 and len(drainers) == 1 and \
            clis[0].ppid == drainers[0][0].pid:
        remedy = ("kill", clis[0])
    pids = sorted(c.pid for c in clis)
    return Finding(
        foreman.name, "P1", CORBATO,
        f"result@{foreman.last_offset} cli {pids}",
        [f"unread {len(foreman.unread)}: {' '.join(foreman.unread)}",
         f"last event result at byte {foreman.last_offset}",
         f"idle cli pid {pids}"], remedy)


def claimed_run(foreman, drainers, procs):
    """P7: the last result says a run is in flight, and no child of the
    CLI and no process working in the lane is one. Nothing then delivers
    the run's end to the foreman."""
    if (foreman.interactive or foreman.unread or not foreman.lane
            or foreman.last_event != "result"
            or not CLAIM.search(foreman.last_result)):
        return None
    mine = {d.pid for d, _ in drainers}
    for drainer, _ in drainers:
        for proc in descendants(drainer.pid, procs):
            mine.add(proc.pid)
            if not is_cli(proc) and proc.ppid != drainer.pid:
                return None
    lane = foreman.lane.rstrip("/")
    for proc in procs:
        if proc.pid in mine or is_cli(proc):
            continue
        if proc.cwd == lane or proc.cwd.startswith(lane + "/"):
            return None
    return Finding(
        foreman.name, "P7", foreman.name,
        f"claim result@{foreman.last_offset}",
        [f"the last result at byte {foreman.last_offset} says: "
         f"{foreman.last_result[:160]!r}",
         f"no child of the CLI and no process in {foreman.lane} runs"], None)


def stale(foreman, drainers, main_info):
    """P2: a drainer reloads from main before each batch of turns, so one
    that began before main changed heals at its next batch, and while a
    turn runs (turns.jsonl is written as it goes) it is no stall either.
    It is one when a turn has ended with a result since main changed and
    the drainer still runs other code: another script, or (a reload keeps
    the start time) another identity in its own "code:" line of the drain
    log (the pid ties the line to the drainer); else a start before main's
    files."""
    if (foreman.last_event != "result"
            or foreman.turns_mtime <= main_info.mtime):
        return None
    bad = []
    for drainer, script in drainers:
        if script != main_info.script:
            bad.append((drainer.pid, f"runs {script}, not {main_info.script}"))
        elif drainer.pid in foreman.codes and main_info.code:
            if foreman.codes[drainer.pid] != main_info.code:
                bad.append((drainer.pid, "loaded code "
                            f"{foreman.codes[drainer.pid]}, main has "
                            f"{main_info.code}"))
        elif drainer.start < main_info.mtime:
            bad.append((drainer.pid, f"began {drainer.start:.0f}, before "
                        f"the main files' mtime {main_info.mtime:.0f}"))
    if not bad:
        return None
    return Finding(foreman.name, "P2", CORBATO,
                   f"drainers {sorted(pid for pid, _ in bad)}",
                   [f"drainer {pid} {why}" for pid, why in bad], None)


def wait_end(start, waits, by_pid):
    """Follows the holder of each lock from the holder START, while that
    holder waits for another lock: ("gone", pid), ("cycle", pid) or None
    when the chain ends in a holder that runs."""
    seen, pid = set(), start
    while True:
        if pid not in by_pid:
            return "gone", pid
        if pid in seen:
            return "cycle", pid
        seen.add(pid)
        if pid not in waits:
            return None
        pid = waits[pid]


def gate_wait(foreman, drainer_owner, procs, locks):
    """P6: a wait on a gate lock is the gate working unless the chain of
    waits ends in a holder that is gone or comes back to a waiter."""
    by_pid = {p.pid: p for p in procs}
    waits = {w: lock.holder for lock in locks for w in lock.waiters}
    pairs, evidence, owner = [], [], None
    for lock in locks:
        mine = [w for w in lock.waiters
                if foreman_of(w, procs, drainer_owner) == foreman.name]
        for waiter in mine:
            end = wait_end(lock.holder, waits, by_pid) \
                if waiter != lock.holder else ("cycle", waiter)
            if not end:
                continue
            kind, pid = end
            holder = by_pid.get(lock.holder)
            holder_foreman = foreman_of(lock.holder, procs, drainer_owner)
            owner = owner or holder_foreman or "unknown"
            argv = " ".join(holder.argv) if holder else "gone"
            pairs.append((waiter, lock.holder))
            evidence.append(f"{kind} at pid {pid}: lock held by pid "
                            f"{lock.holder} ({holder_foreman}: {argv}); "
                            f"waiter {waiter}")
    if not pairs:
        return None
    return Finding(foreman.name, "P6", owner, f"waits {sorted(pairs)}",
                   evidence, None)


def evaluate(foremen, procs, locks, main_info, now):
    """The findings of one scan: at most one per foreman and predicate."""
    all_drainers = {f.name: drainers_of(f, procs) for f in foremen}
    drainer_owner = {d.pid: name for name, ds in all_drainers.items()
                     for d, _ in ds}
    findings = []
    for foreman in foremen:
        drainers = all_drainers[foreman.name]
        findings.append(held(foreman, drainers, procs))
        findings.append(stale(foreman, drainers, main_info))
        findings.append(claimed_run(foreman, drainers, procs))
        # A deferred coordinator waits for admission, a stated reason, until
        # its oldest unread message is DEFERRED_GRACE old (every refusal
        # rewrites STATE.deferred, so its age says nothing); after that it
        # is P3 once per oldest unread.
        waiting = (foreman.deferred
                   and now - foreman.oldest_mtime < DEFERRED_GRACE)
        if (foreman.unread and not drainers and not foreman.interactive
                and not waiting):
            findings.append(Finding(
                foreman.name, "P3", CORBATO,
                "unread, no drainer" + (f", deferred, oldest "
                                        f"{foreman.oldest_unread}"
                                        if foreman.deferred else ""),
                [f"unread {len(foreman.unread)}: {' '.join(foreman.unread)}",
                 "no drainer alive"], None))
        if "permission denied:" in foreman.last_log and \
                foreman.turns_mtime <= foreman.log_mtime:
            findings.append(Finding(
                foreman.name, "P4", foreman.name,
                f"denied {foreman.last_log}", [foreman.last_log], None))
        if foreman.unread and foreman.interactive:
            findings.append(Finding(
                foreman.name, "P5", BROOKS, "unread, interactive",
                [f"unread {len(foreman.unread)}: {' '.join(foreman.unread)}",
                 "interactive: whoever sits in the session reads them"],
                None))
        findings.append(gate_wait(foreman, drainer_owner, procs, locks))
    return [f for f in findings if f]


def confirm(findings, ledger):
    """(confirmed, new ledger): the model's Observe and Report.

    An entry holds `seen`, its sightings `count` (at most CONFIRM_AT) and
    the fingerprint `reported`; an entry no finding matches is dropped.
    The new ledger already marks the confirmed findings as reported; scan
    undoes that for a send that failed.
    """
    new, confirmed = {}, []
    for finding in findings:
        key = f"{finding.foreman}|{finding.predicate}"
        old = ledger.get(key, {})
        count = old.get("count", 0) + 1 \
            if old.get("seen") == finding.fingerprint else 1
        count = min(count, CONFIRM_AT)
        reported = old.get("reported")
        if count >= CONFIRM_AT and reported != finding.fingerprint:
            confirmed.append(finding)
            reported = finding.fingerprint
        new[key] = {"seen": finding.fingerprint, "count": count,
                    "reported": reported}
    return confirmed, new


def append_log(path, line):
    with open(path, "a", encoding="utf-8") as f:
        f.write(line + "\n")


def describe(finding):
    return (f"liveness scan: {finding.foreman} {finding.predicate}; owner "
            f"{finding.owner}; evidence: {'; '.join(finding.evidence)}; "
            f"remedy: {finding.remedy}")


def recipient(finding, cache_dir, lamport):
    """The owner of the cause when it has a session here, else LAMPORT.
    A finding about the owner's own inbox goes to LAMPORT: the message
    would add the unread it reports (P1 and P3 report an unread inbox)."""
    if (finding.owner == finding.foreman
            and finding.predicate in ("P1", "P3")):
        return lamport
    if STATE_FILE.fullmatch(finding.owner + ".session.json") and \
            os.path.exists(os.path.join(
                cache_dir, finding.owner + ".session.json")):
        return finding.owner
    return lamport


def resolve(value):
    return value() if callable(value) else value


def scan(cache_dir, procs, locks, main_info, ledger_path, log_path, lamport,
         send, kill, now=time.time):
    """One scan under an exclusive flock of the ledger. PROCS, LOCKS,
    MAIN_INFO and NOW (epoch seconds) are data or callables that read them,
    called under the lock (the model's observe-after-lock)."""
    with open(ledger_path, "a+", encoding="utf-8") as f:
        fcntl.flock(f, fcntl.LOCK_EX)
        f.seek(0)
        try:
            ledger = json.loads(f.read() or "{}")
        except ValueError:
            ledger = {}
        foremen = read_foremen(cache_dir)
        seen_at = {x.name: x.last_offset for x in foremen}
        findings = evaluate(foremen, resolve(procs), resolve(locks),
                            resolve(main_info), resolve(now))
        confirmed, new = confirm(findings, ledger)
        for finding in confirmed:
            key = f"{finding.foreman}|{finding.predicate}"
            try:
                send(recipient(finding, cache_dir, lamport),
                     describe(finding))
            except Exception as e:
                new[key]["reported"] = ledger.get(key, {}).get("reported")
                append_log(log_path, f"send failed {finding.foreman} "
                           f"{finding.predicate}: {e}")
                continue
            append_log(log_path, f"report {finding.foreman} "
                       f"{finding.predicate} owner {finding.owner}")
            if finding.remedy and finding.remedy[0] == "kill":
                cli = finding.remedy[1]
                now = read_foreman(finding.foreman, os.path.join(
                    cache_dir, finding.foreman + ".session.json"))
                if (now.last_event != "result" or not now.unread
                        or now.last_offset != seen_at[finding.foreman]
                        or now.unread_mtime > now.turns_mtime):
                    append_log(log_path, f"kill {cli.pid} skipped: "
                               f"{finding.foreman} moved on")
                    continue
                try:
                    kill(cli)
                    append_log(log_path, f"kill {cli.pid} {finding.foreman} "
                               f"{finding.predicate}")
                except OSError as e:
                    append_log(log_path, f"kill {cli.pid} failed: {e}")
        f.seek(0)
        f.truncate()
        f.write(json.dumps(new, sort_keys=True))
        f.flush()
        os.fsync(f.fileno())
    return confirmed


def read_procs():
    with open("/proc/stat", encoding="utf-8") as f:
        boot = next(int(line.split()[1]) for line in f
                    if line.startswith("btime"))
    ticks = os.sysconf("SC_CLK_TCK")
    procs = []
    for entry in os.listdir("/proc"):
        if not entry.isdigit():
            continue
        try:
            with open(f"/proc/{entry}/stat", encoding="utf-8") as f:
                rest = f.read().rsplit(")", 1)[1].split()
            with open(f"/proc/{entry}/cmdline", "rb") as f:
                argv = f.read().decode("utf-8", "replace").split("\0")[:-1]
        except OSError:
            continue
        try:
            cwd = os.readlink(f"/proc/{entry}/cwd")
        except OSError:
            cwd = ""
        procs.append(Proc(int(entry), int(rest[1]),
                          boot + int(rest[19]) / ticks, argv, cwd,
                          int(rest[19])))
    return procs


def read_locks():
    """A Lock per lock of /proc/locks; a line with `->` is a waiter of the
    lock above it."""
    locks = []
    with open("/proc/locks", encoding="utf-8") as f:
        for line in f:
            tokens = line.split()
            if "->" in tokens:
                tokens.remove("->")
                if locks and len(tokens) > 4:
                    locks[-1].waiters.append(int(tokens[4]))
            elif len(tokens) > 4:
                locks.append(Lock(int(tokens[4]), []))
    return locks


def imported_modules(script):
    """SCRIPT and the sibling modules it imports, transitively."""
    # A regex, not ast: only a module named by a line-leading `import X` or
    # `from X` counts, which is the form foreman_session.py and its siblings
    # use; a missed module makes P2 miss a stale drainer, never invent one.
    directory = os.path.dirname(script)
    found, todo = [], [script]
    while todo:
        path = todo.pop()
        if path in found or not os.path.exists(path):
            continue
        found.append(path)
        with open(path, encoding="utf-8") as f:
            for name in re.findall(r"^(?:import|from) (\w+)", f.read(),
                                   re.MULTILINE):
                todo.append(os.path.join(directory, name + ".py"))
    return found


def code_identity(script):
    """A short digest of SCRIPT and the sibling modules it imports (their
    names and bytes, not their paths or times): the same for the same code
    wherever it lies, and not for a changed module."""
    digest = hashlib.sha256()
    for path in sorted(imported_modules(script)):
        digest.update(os.path.basename(path).encode() + b"\0")
        with open(path, "rb") as f:
            digest.update(f.read() + b"\0")
    return digest.hexdigest()[:12]


def main_copy(path):
    """The copy of `path` in the main checkout, as its real path: `path`
    with its /lanes/lane-N part removed, or the real path of `path` itself
    when it is not in a lane. The innermost lane counts, as a test's
    temporary tree may stand in one. Whether main has the file is for the
    caller (foreman_session.main_script)."""
    path = os.path.realpath(path)
    index = path.rfind("/lanes/lane-")
    if index < 0:
        return path
    rest = path.find("/", index + len("/lanes/lane-"))
    return path[:index] + path[rest:] if rest >= 0 else path


def main_checkout():
    return os.path.dirname(main_copy(__file__))


def read_main_info():
    script = os.path.join(main_checkout(), "foreman_session.py")
    return MainInfo(script,
                    max(mtime_of(p) for p in imported_modules(script)),
                    code_identity(script))


def verified_kill(seen, read, kill):
    """Kills the CLI SEEN by the scan only if, in one fresh snapshot, that
    pid has the same start ticks, argv and parent and no child: the pid may
    have been reused, even as another foreman's CLI, since the scan read
    it. The caller holds a pidfd of the pid, so no reuse follows this
    check (see kill_pidfd)."""
    procs = read()
    now = next((p for p in procs if p.pid == seen.pid), None)
    if (now is None or (now.ticks, now.argv, now.ppid) !=
            (seen.ticks, seen.argv, seen.ppid) or not is_cli(now)
            or any(p.ppid == seen.pid for p in procs)):
        raise OSError(f"pid {seen.pid} is no longer the idle CLI seen")
    kill(seen.pid)


SYS_PIDFD_SEND_SIGNAL = 424  # pidfd_send_signal(2); same on every arch
SYS_PIDFD_OPEN = 434          # since Linux 5.3 and 5.1 (pidfd_open(2))


def syscall(number, *args):
    """A raw Linux syscall: the hermetic Python of the Bazel tests has no
    os.pidfd_open, so one path through libc serves both."""
    libc = ctypes.CDLL(None, use_errno=True)
    result = libc.syscall(number, *args)
    if result < 0:
        err = ctypes.get_errno()
        raise OSError(err, os.strerror(err))
    return result


def kill_pidfd(seen):
    """SIGTERM to SEEN through a pidfd opened before the check. SIGTERM is
    never escalated; a process of another user fails with EPERM, logged."""
    fd = syscall(SYS_PIDFD_OPEN, seen.pid, 0)
    try:
        verified_kill(
            seen, read_procs,
            lambda _: syscall(SYS_PIDFD_SEND_SIGNAL, fd, signal.SIGTERM,
                              None, 0))
    finally:
        os.close(fd)


def run(cache_dir):
    """The real scan: /proc, /proc/locks and Main's checkout."""
    os.makedirs(cache_dir, exist_ok=True)
    script = os.path.join(main_checkout(), "foreman_session.py")

    def send(name, text):
        env = dict(os.environ, **{SUPPRESS: "1"})
        subprocess.run(
            [sys.executable, "-I", script,
             os.path.join(cache_dir, name + ".session.json"), text],
            env=env, check=True)

    return scan(cache_dir, read_procs, read_locks, read_main_info,
                os.path.join(cache_dir, LEDGER), os.path.join(cache_dir, LOG),
                LAMPORT, send, kill_pidfd)


def after_event(cache_dir, environ, run=run):
    """Scans after a send or a batch; never raises, never nests."""
    if environ.get(SUPPRESS):
        return
    try:
        run(cache_dir)
    except Exception as e:
        try:
            append_log(os.path.join(cache_dir, LOG), f"scan failed: {e!r}")
        except OSError:
            pass


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache-dir",
                        default=os.path.expanduser("~/.cache/dcfs"))
    parser.add_argument("--dry-run", action="store_true",
                        help="print the findings; send and kill nothing")
    args = parser.parse_args(argv)
    if args.dry_run:
        findings = evaluate(read_foremen(args.cache_dir), read_procs(),
                            read_locks(), read_main_info(), time.time())
        json.dump([f._asdict() for f in findings], sys.stdout, indent=1)
        sys.stdout.write("\n")
        return 0
    run(args.cache_dir)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
