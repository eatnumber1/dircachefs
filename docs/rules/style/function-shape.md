---
id: rule-function-shape
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.6a
order: 10
layout: block
title: Shape of a function that does several things
index: style
index_order: 400
index_text: A function that does several things is guards, then one straight line of effects; the signature says whether it can fail; program output is `absl::PrintF` (russ, 2026-10-10).
---

A reader should understand a region of code without a distant region of code.

<!-- background -->

**The principle behind every rule in this section** (russ, 2026-10-11):
"the region of code you should have to read to understand that same
region of code should be as small as possible. If I have to look far
away to see 'oh, the else branch on this if statement is only reachable
in the happy path of the thing we did before', that's a long-distance
jump I have to do to understand the code." Each rule below removes a
kind of long-distance jump: handling a failure next to the call that
produced it (not in an `else` three branches down, not in a status
checked later); undo declared beside the thing it undoes and cancelled
at the one commit point; a bare call whose signature says it cannot
fail (no checking elsewhere to find out); a helper when the same
handling repeats, so the reader learns it once; a kept ladder with its
reason at the declaration, so the reader need not reconstruct it; and
1.10a's "no code for the impossible", because a branch that cannot be
reached makes the reader search for how it could be. clang-tidy's
cognitive-complexity threshold (nesting-weighted) is the mechanical
proxy for the same thing. When two shapes both obey the letter of these
rules, pick the one that keeps the reader's eyes in one place.

russ, 2026-10-10, rewriting `SwitchTo` in `backing.cc`. The shape he
wants, as the worked example:

```c++
absl::StatusOr<SavedGroups> SwitchTo(const Credentials &caller) {
  RET_CHECK_EQ(FsUid(), 0u) << "credential switch already active";
  RET_CHECK_EQ(FsGid(), 0u) << "credential switch already active";
  ASSIGN_OR_RETURN(SavedGroups saved, GetGroups());
  absl::Cleanup restore_root = [&saved] { RestoreRoot(saved); };
  RETURN_IF_ERROR(syscalls::setfsgid(caller.gid));
  RETURN_IF_ERROR(syscalls::setgroups(caller.groups));
  RETURN_IF_ERROR(syscalls::setfsuid(caller.uid));
  std::move(restore_root).Cancel();
  return saved;
}
```

Why `setfsuid` returns a `Status` here when the syscall reports no error:
russ, 2026-10-10, once the reviewer showed an unmapped id is possible
under idmapped mounts: "Ok, so it's possible then. In that case, do the
check in syscalls.h and make the setfsgid/setfsuid functions return a
Status." The wrapper refuses the query sentinel (-1) with EINVAL, calls
the syscall, reads the id back with the sentinel form, which setfsuid(2)
documents as the only way to detect failure, and returns EPERM if it did
not take. That is 1.5's "failure comes back inside the result, decoded by
the wrapper" case, and the caller is back to the general form with no
guard and no comment.

(russ's original had `absl::Cleanup restore_root([&saved]() {...});` and
a `// ... is guaranteed to never fail` comment on each bare call; the
form above applies the rulings of 2026-10-10 below.)

What it replaced had an `absl::Status status;` filled by three
`if (status.ok())` steps, a nested block for the last one, a hand-written
`RestoreRoot` in the error branch, read-back checks for a case no FUSE
request can produce (the kernel never sends a request whose uid or gid
is unmapped in the connection's user namespace: `fuse_simple_request`
fails the caller with EOVERFLOW first, fs/fuse/dev.c), and
`dcfs::`-qualified names.
