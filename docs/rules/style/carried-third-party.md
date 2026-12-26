---
id: rule-carried-third-party
kind: local
mechanized: repo_shape:carried_copies
audience: [author, style-review]
strength: rule
section: 3
order: 80
layout: bullet
title: Carried third-party code
index: style
index_order: 590
index_text: Unmodified third-party code we carry copies of is exempt from our rules; if we modify it, all of it matches our rules, with TDD (russ, 2026-10-19: "However, if we need to modify the code at all, it must all be changed to match our rules (including TDD testing!!!!).").
---

Unmodified third-party code we carry is a row of `tools/carried_copies.txt`
and exempt from our rules; to change a copy, mark its row `modified` in the
same commit: it is then ours, test first.

<!-- background -->

Unmodified third-party code we carry copies of (like `fhtest.c`) is exempt
from all of our rules. If we modify it at all, all of it must be changed to
match our rules, including TDD testing (russ, 2026-10-19: "unmodified
third-party code we carry copies of (like fhtest.c) is exempt from all of
our rules. However, if we need to modify the code at all, it must all be
changed to match our rules (including TDD testing!!!!)."). Each carried copy
is a row of `tools/carried_copies.txt` with its upstream source, pin, sha256
and whether it is modified, and so is every `.c` file of ours under
`tools/` and `test/qemu/` and every `.c`, `.cc` and `.h` file under
`third_party/`. `tools/repo_shape.py`
fails on one with no row and on an `unmodified` copy whose sha256 is not
the recorded one; `//tools:format` and the SPDX check skip the `unmodified`
copies and read the rest. To change a copy, mark its row `modified` in the
same commit: it is then ours, test first, with every check (plan 25.63).
