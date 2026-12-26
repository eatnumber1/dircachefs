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
index_text: dcfs never unmounts itself: on a backing failure or a signal it leaves a dead mount until the administrator's umount, and a start that fails leaves no mount (russ, 2026-12-11).
---

dcfs must not unmount a dcfs mount. After a backing failure, dcfs must leave
the dead mount. After a signal, dcfs must leave the dead mount. Before the
mount, dcfs must run each fallible startup step.

<!-- background -->

**dcfs never unmounts itself; the administrator's `umount` is the way a
dcfs mount goes away.** russ, 2026-12-11: "On a backing failure do not
unmount. We can be a dead mount until the administrator intervenes." And:
"Yes, on a signal just leave a dead mount."

So when the backing fails, and when dcfs is stopped by a signal, the mount
stays in place and dead until the administrator unmounts it.

**A start that fails leaves nothing.** A dead mount left by a start that
failed would be there while mount(8) reports the failure, and systemd would
count the mount unit mounted. russ chose, 2026-12-11, "Option 1", which was
put to him as: do everything that can fail before the mount, so a failed start
leaves nothing. So a start attaches its mount last (row F1453): the mount is
made detached, everything that can fail is done on it, the FUSE handshake
included, and the mount wrapper attaches it as its last step ("The wrapper",
"A mount attached last"). A start that fails before that closes the mount's
descriptor, and the mount goes with it.

A daemon that leaves a dead mount leaves its lock file in `/run/dcfs` too, as
a killed daemon does, so that the administrator's umount waits for it to
exit.

**Mechanically:** `PrepareDaemonFiles` and `PublishDaemonFiles`
(`dcfs/umount_helper.h`; `umount_helper_test`'s `PrepareDaemonFilesTest`
and `PublishDaemonFilesTest`); `formal/instance.tla` checks the start's
order (`FailedLeavesNothing`, with the known bug
`instance_attach_first`) and the dead mount's files
(`instance_dead_mount_removes_files`).
