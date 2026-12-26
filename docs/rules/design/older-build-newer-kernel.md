---
id: rule-older-build-newer-kernel
kind: local
mechanized: none
audience: [author, correctness, protocol]
strength: rule
section: test-minimum-kernel
order: 20
layout: bullet
title: An older dcfs works on a newer kernel
index: code
index_order: 61
index_text: A dcfs built for an older kernel keeps working on newer kernels, so long as the kernel keeps its backwards compatibility promise (russ, 2026-12-22).
---

A dcfs built for an older kernel keeps working on newer kernels while the
kernel keeps its compatibility promise: the FUSE code reads a longer struct by
the part it knows (where nothing follows it), answers an unknown opcode
`ENOSYS`, grants no INIT flag it does not know, accepts a newer minor and
replies its own, and never refuses a kernel for its release being newer.
fuse_wire_test, fuse_init_policy_test and session_loop_test refuse all but the
last.

<!-- background -->

**A dcfs built for an older kernel keeps working on newer kernels.**
russ, 2026-12-22: "let's add a new rule that dcfs built for an older
kernel keeps working on newer kernels, so long as the kernel's backwards
compatibility promise is kept". A kernel upgrade must not need a dcfs
upgrade.

What that asks of the FUSE protocol code:

- **A struct that grew at its end is read by the part dcfs knows.** The
  kernel can send a longer struct whatever minor dcfs named, so where the
  struct ends the request, bytes after it are ignored
  (`ArgReader::LastStruct` in `fusewire/fuse_wire.cc`; `fuse_wire_test`'s
  `ALongerHeaderWithNothingAfterItIsReadByItsPrefix`). Where a name or
  data follows the struct, the size stays exact: a longer struct there
  would break every server, so the kernel makes it depend on the minor
  (`fuse_create_in`, `fuse_write_in`) or a flag (`FUSE_SETXATTR_EXT`).
- **An opcode dcfs does not know is answered `ENOSYS`,** which the kernel
  takes as "not implemented"
  (`AnUnknownOrUnservedOpcodeIsUnsupported`).
- **An INIT flag dcfs does not know is not granted, and a protocol minor
  above dcfs's own is accepted;** neither stops the mount
  (`AFlagDcfsDoesNotKnowIsNotGranted`, `AnInitOfANewerMinorIsServed`).
- **dcfs replies its own minor, never the kernel's.** The kernel chooses
  struct layouts by the lower of the two, so a dcfs that repeated a newer
  minor would be sent layouts it does not know
  (`TheReplyCarriesTheGrantsAndTheLimits`).
- **dcfs does not refuse a kernel for its release being newer.**

The rule covers what the kernel promises. A new protocol major is not
promised, and dcfs refuses it. A kernel that lacks something dcfs needs
is refused too, whatever its age.
