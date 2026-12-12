---
id: rule-dcfs-never-unmounts
kind: local
mechanized: none
audience: [author, correctness, protocol]
strength: rule
section: dcfs-never-unmounts
order: 10
layout: block
title: dcfs never unmounts itself
index: code
index_order: 470
index_text: dcfs never unmounts itself: on a backing failure or a signal it leaves a dead mount until the administrator's umount, and a start does what can fail before it mounts (russ, 2026-12-11).
---

**dcfs never unmounts itself; the administrator's `umount` is the way a
dcfs mount goes away.** russ, 2026-12-11: "On a backing failure do not
unmount. We can be a dead mount until the administrator intervenes." And:
"Yes, on a signal just leave a dead mount."

So when the backing fails, and when dcfs is stopped by a signal, the mount
stays in place and dead until the administrator unmounts it. This covers
dcfs's own decision to unmount. The administrator's `umount` is how a
dcfs mount goes away.

**A start does what can fail before it mounts.** A start that failed after
mount(2) would leave a dead mount while mount(8) reports the failure, and
systemd would count the mount unit mounted. russ chose, 2026-12-11, "Option
1", which was put to him as: do everything that can fail before the mount,
so a failed start leaves nothing; only the kernel refusing the FUSE
handshake remains after mount(2), and that case leaves a dead mount with an
ERROR. So the umount helper's lock file in `/run/dcfs` is made and locked
before the mount under a name of the daemon's own, and after it only renamed
to the mount's device's name (docs/design.md, "Unmount"). What can still fail
before that rename, a procfs read or a tmpfs rename out of memory or a signal
while the daemon waits for an earlier daemon of the same device number, ends
as the refused handshake does: a dead mount and an ERROR; nothing can fail
after it.

A daemon that leaves a dead mount leaves its lock file in `/run/dcfs` too, as
a killed daemon does, so that the administrator's umount waits for it to
exit.

**Mechanically:** none yet. The code for this is in review on another
branch and is not on main; `formal/instance.tla` checks the start's order
(`FailedLeavesNothing`, with the known bug `instance_prepare_after_mount`)
and the dead mount's files (`instance_dead_mount_removes_files`).
