---
id: rule-python-style
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 5
order: 10
layout: bullet
title: Python style
index: style
index_order: 640
index_with: host-tooling-has-style
---

Google Python Style Guide, 80 columns; a formatter pinned through Bazel
joins `//tools:format_test` in phase 7. Python is host-side tooling and
tests, 13 files: `tools/sbom/` (2), `tools/man/` (1), `man/` (2),
`third_party/alpine/` (2: `apk.py`, `signature_test.py`),
`third_party/debian/scripts/` (3: `mkrootfs.py` and its two tests),
`third_party/linux/kernel_config_test.py` and `test/qemu/scripts/`
(`mkmodules.py` and its test). Python 3.12 from the hermetic
`rules_python` toolchain, standard library only.
