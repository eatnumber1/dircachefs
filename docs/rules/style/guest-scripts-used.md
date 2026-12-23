---
id: rule-guest-scripts-used
kind: local
mechanized: repo_shape:guest_scripts_used
audience: [author, style-review]
strength: rule
section: 4
order: 110
layout: bullet
title: Every guest script is used
index: tests
index_order: 60
index_text: Every guest script is used by a test, is a named helper or is sourced by another guest script (step 26.13), and every disabled guest check is named in README.md's Limitations (step 26.13).
---

Every `test/qemu/guest/*.sh` is the `guest_script` of a test, is sourced by
another guest script, or is a named helper in `tools/repo_shape.py`'s
exception list.

<!-- background -->

**Every guest script is used** (step 26.13, commit 218891b8): each
`test/qemu/guest/*.sh` is the `guest_script` of a test in
`test/qemu/BUILD.bazel` (a `%s` template counts), is sourced by another
guest script (a helper library), or is one of the named helpers in the
exception list of `tools/repo_shape.py`'s docstring (`lib.sh`,
`pjdfstest_lib.sh`, `init`, `systemd_install.sh`, `systemd_run.sh`). A
script that no test runs checks nothing and rots; `//tools:repo_shape_test`
refuses it.
