---
id: rule-new-guest-script-thin-glue
kind: local
mechanized: [repo_shape:guest_shell_lines, repo_shape:new_guest_script_thin_glue]
audience: [author, style-review]
strength: rule
section: 4
order: 100
layout: bullet
title: A new guest script is thin glue
index: tests
index_order: 50
index_text: No new shell for guest tests (from step 25.34): a new guest test is a `qemu_cc_test`, a new guest script is thin glue, and the shell under `test/qemu/` only shrinks (orchestrator ruling, 2026-10-18; F155, 2026-10-25).
---

An author must not add a guest script without the approval of russ. A new
guest script must not define a function. A new guest script must end with a
C++ binary. A commit must not grow guest shell.

<!-- background -->

**A new guest script is thin glue, and guest shell only shrinks**
(orchestrator ruling, 2026-10-18, from the 17.6 style review; widened after
25.170's worker put 127 lines into `test/qemu/guest/cost_lib.sh` and grew
`guest/init` and `scripts/mkinitramfs.sh` with it, russ, 2026-10-25:
"Remember the rule about no new shell scripts" and "is this something the
code reviewer would have flagged, or a tool we have would have blocked?"):
a new guest script sources `lib.sh`, uses its helpers, defines no functions
and ends by running one C++ binary (until 25.34's helpers are submitted, that
binary may go in the shared initramfs; afterwards it moves to its own
`qemu_cc_test`); and no shell under `test/qemu/` grows: every shell file
there, the guest's `init` included, holds no more code lines than
`tools/repo_shape_guest_shell_lines.txt` counts, a list that only shrinks,
so the new logic of a test goes into the C++ that serves it.

**The ban is never a reason to design around it** (russ, 2026-11-01: "The
ban on more shell is never reason to design around it. The ban is there to
force rewrites into C++, not change design decisions to avoid existing
shell."). When this ratchet blocks a change, the change rewrites the shell
it touches into C++, as much as it needs, and the design is chosen on its
merits: "needs less shell" counts neither for a design nor against it.
