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
index_text: dcfs never unmounts itself: on a backing failure or a signal it leaves a dead mount until the administrator's umount (russ, 2026-12-11).
---

**dcfs never unmounts itself; the administrator's `umount` is the way a
dcfs mount goes away.** russ, 2026-12-11: "On a backing failure do not
unmount. We can be a dead mount until the administrator intervenes." And:
"Yes, on a signal just leave a dead mount."

So when the backing fails, and when dcfs is stopped by a signal, the mount
stays in place and dead until the administrator unmounts it. This covers
dcfs's own decision to unmount. The administrator's `umount` is how a
dcfs mount goes away.

**Mechanically:** none yet. The code for this is in review on another
branch and is not on main.
