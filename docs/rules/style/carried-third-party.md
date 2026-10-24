---
id: rule-carried-third-party
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 3
order: 80
layout: bullet
title: Carried third-party code
---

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
the recorded one; `format.py` and the SPDX check skip the `unmodified`
copies and read the rest. To change a copy, mark its row `modified` in the
same commit: it is then ours, test first, with every check (plan 25.63).
