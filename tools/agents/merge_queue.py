# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Pure transitions of formal/merge_queue.tla (F1080); land owns the I/O.

The reviewed tip is part of a member's identity. The model fixes branches
at Enqueue; changing a real branch therefore requires a fresh admission.
One method is no transition of the model: retip, which gives an ejected
commit its new id. The model has no commit ids (row F1360).
"""

import copy


class QueueState:
    """FIFO membership and one current test, with no repository side effects."""

    def __init__(self, batch_size):
        if type(batch_size) is not int or batch_size < 1:
            raise ValueError("batch size must be a positive integer")
        self.batch_size = batch_size
        self.limit = batch_size
        self.waiting = []
        self.current = None
        self.ejected = []

    def enqueue(self, lane, branch, tip):
        """Enqueue: an identical admission is idempotent, never reordered."""
        member = {"lane": lane, "branch": branch, "tip": tip}
        if not all(isinstance(value, str) and value
                   for value in member.values()):
            raise ValueError("a member needs lane, branch and reviewed tip")
        for entry in self.waiting:
            if entry["lane"] == lane:
                if entry != member:
                    raise ValueError("queued member changed: invalidate first")
                return
            if entry["branch"] == branch or entry["tip"] == tip:
                raise ValueError("duplicate queued branch or tip")
        if any(entry["tip"] == tip for entry in self.ejected):
            raise ValueError("tip was already ejected; review a new commit")
        self.waiting.append(member)

    def start_test(self, base):
        """StartTest: only the head prefix, capped by the split limit."""
        if not isinstance(base, str) or not base:
            raise ValueError("base must be a nonempty string")
        if self.current is not None:
            raise ValueError("test already in flight")
        if not self.waiting:
            return None
        self.current = {"base": base,
                        "members": copy.deepcopy(self.waiting[:self.limit])}
        return copy.deepcopy(self.current)

    def invalidate(self, base, tips=None):
        """Invalidate: a move drops evidence, not the remaining FIFO order."""
        if not isinstance(base, str) or not base:
            raise ValueError("base must be a nonempty string")
        if tips is None:
            tips = {}
        if not isinstance(tips, dict):
            raise ValueError("tips must be a dictionary")
        changed = [entry for entry in self.waiting
                   if entry["lane"] in tips
                   and tips[entry["lane"]] != entry["tip"]]
        stale = self.current is not None and self.current["base"] != base
        if not changed and not stale:
            return False
        split_prefix = self.waiting[:self.limit]
        self.waiting = [entry for entry in self.waiting if entry not in changed]
        if not self.waiting or any(entry in changed for entry in split_prefix):
            self.limit = self.batch_size
        if stale or (self.current is not None and any(
                entry in changed for entry in self.current["members"])):
            self.current = None
        return True

    def shrink(self, size):
        """Split: the next test is at most the first `size` members.

        Only between tests: a test in flight keeps its members, and a limit
        below their count is a record from_record rejects as corrupt.
        """
        if self.current is not None:
            raise ValueError("test already in flight")
        if type(size) is not int or size < 1:
            raise ValueError("size must be a positive integer")
        self.limit = min(self.limit, size)

    def restart(self):
        """Restart: forget in-flight work and split level, not admissions."""
        self.current = None
        self.limit = self.batch_size

    def apply(self, result, base, passed, target=None):
        """Apply/Matches, Land and Reject (the split action in the design).

        Comparing the entire snapshot, including base and reviewed tips,
        excludes the stalePass control. Land removes exactly that prefix,
        excluding halfLandsWhole. Only a named singleton failure is ejected.
        """
        if not isinstance(base, str) or not base:
            raise ValueError("base must be a nonempty string")
        if not isinstance(passed, bool):
            raise ValueError("passed must be a boolean")
        if passed and target is not None:
            raise ValueError("a passing result cannot name a failing target")
        if self.current is None or result != self.current:
            return "dropped"
        if self.invalidate(base):
            return "invalidated"
        count = len(self.current["members"])
        if (not passed and count == 1
                and (not isinstance(target, str) or not target)):
            raise ValueError("a singleton failure needs the failing target")
        if passed:
            self.waiting = self.waiting[count:]
            self.limit = self.batch_size
            action = "landed"
        elif count > 1:
            self.limit = (count + 1) // 2
            # Reject removes at least one member from the next tested prefix.
            # Split retests are therefore bounded by the original batch size,
            # not an infrastructure retry loop (formal/merge_queue.tla:Reject).
            assert self.limit < count
            action = "split"
        else:
            self.ejected.append(dict(self.waiting.pop(0), target=target))
            # Apply completes at most batch_size identities. Retain that
            # completion window, not an independently chosen history cap
            # (formal/merge_queue.tla:StartTest and Land).
            self.ejected = self.ejected[-self.batch_size:]
            self.limit = self.batch_size
            action = "ejected"
        self.current = None
        return action

    def forget(self, members):
        """Drop landed `members` from the waiting list.

        Resets the split limit. No test may be in flight; the members'
        fast-forward already happened.
        """
        if self.current is not None:
            raise ValueError("test already in flight")
        self.waiting = [m for m in self.waiting if m not in members]
        self.limit = self.batch_size

    def retip(self, old, new):
        """Gives the ejected commit `old` its new id, `new`.

        It is the same change under another id (land rewrote its message,
        F1360) and stays refused (enqueue). A commit that was not ejected
        changes nothing. No action of formal/merge_queue.tla."""
        if not isinstance(new, str) or not new:
            raise ValueError("a tip must be a nonempty string")
        for entry in self.ejected:
            if entry["tip"] == old:
                entry["tip"] = new

    def record(self):
        """The persisted form of the state, a copy that from_record reads."""
        return copy.deepcopy({"version": 1, "batch_size": self.batch_size,
                              "limit": self.limit, "waiting": self.waiting,
                              "current": self.current, "ejected": self.ejected})

    @classmethod
    def from_record(cls, record):
        """Reject corrupt state rather than silently lose queued branches."""
        if not isinstance(record, dict) or record.get("version") != 1:
            raise ValueError("unknown merge queue record")
        state = cls(record.get("batch_size"))
        limit = record.get("limit")
        if type(limit) is not int or not 1 <= limit <= state.batch_size:
            raise ValueError("invalid merge queue split limit")
        if not isinstance(record.get("waiting"), list):
            raise ValueError("invalid merge queue membership")
        for entry in record["waiting"]:
            if (not isinstance(entry, dict)
                    or set(entry) != {"lane", "branch", "tip"}):
                raise ValueError("invalid merge queue member")
            before = len(state.waiting)
            state.enqueue(**entry)
            if len(state.waiting) == before:
                raise ValueError("duplicate merge queue member")
        state.limit = limit
        current = record.get("current")
        if current is not None:
            if (not isinstance(current, dict)
                    or set(current) != {"base", "members"}
                    or not isinstance(current["base"], str)
                    or not current["base"]
                    or not isinstance(current["members"], list)
                    or not current["members"]
                    or len(current["members"]) > limit
                    or current["members"] != state.waiting[
                        :len(current["members"])]):
                raise ValueError("invalid merge queue current test")
            state.current = copy.deepcopy(current)
        ejected = record.get("ejected")
        if not isinstance(ejected, list) or not all(
                isinstance(entry, dict)
                and set(entry) == {"lane", "branch", "tip", "target"}
                and all(isinstance(value, str) and value
                        for value in entry.values())
                for entry in ejected):
            raise ValueError("invalid merge queue ejections")
        state.ejected = copy.deepcopy(ejected[-state.batch_size:])
        return state
