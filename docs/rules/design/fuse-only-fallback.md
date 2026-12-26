---
id: rule-fuse-only-fallback
kind: local
mechanized: none
audience: [author, correctness]
strength: rule
section: fuse-only-fallback
order: 10
layout: block
title: FUSE-only machinery is a fallback with an expiry
index: code
index_order: 320
index_text: FUSE-only machinery is a fallback with an expiry (russ, 2026-10-11).
---

The workaround for a FUSE limitation must come before the kernel patch. The
comment of a workaround must name the kernel patch that replaces the
workaround. When the production kernel contains the kernel patch, an author
must delete the workaround.

<!-- background -->

Some of what dcfs ships exists only because it is a FUSE daemon standing
in for a filesystem: the umount helper and its per-mount lock files (the
kernel does not wait for a plain `fuse` daemon at unmount), the fusectl
dependence of that helper, the handle work that connectable handles would
make unnecessary. russ: this was always the intent, the timeline is just
long. The rule (russ, 2026-10-11, corrected the same day): a corner that
exists only because we are a FUSE daemon gets its workaround first, in
wrapper code or as a documented limitation, because the kernel's
timelines are so long that filing the patch last in our own order adds
no time to when it lands; the patch (`docs/plan/notes/kernel-patches.md`)
is sent after everything else is done, and the workaround is written to
be deleted: a comment at its top naming the patch that retires it, no new
features once the patch is sent, deletion when the production kernel has
it. The
synchronous `FUSE_DESTROY` opt-in (patch 6) retires the most at once: the
umount helper, the lock files, the fusectl dependence and the
mount-after-unmount limitation.

Over-mounting is not FUSE-only machinery and stays: dcfs opens SOURCE as a
directory before mounting and never uses a path again, so `mount -t dcfs ...
/srv/media /srv/media` hides the backing under dcfs, which is also the hygiene
property russ values (nothing reaches the backing except through the daemon's
descriptor). Production mounts the disk by fstab at a raw path and serves it
from there (the native-type capture that once mounted the block device itself
was deleted in plan step 15.11).
