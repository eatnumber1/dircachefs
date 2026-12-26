---
id: rule-python-tests
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 5
order: 30
layout: bullet
title: Python tests
index: style
index_order: 1060
index_with: adl-hooks-hidden-friends
---

A Python test must use `unittest`. A Python test must have an explicit size.
A Python test must read the path of each data file from an argument. A Python
test must run on the host.

<!-- background -->

Tests are `unittest` classes in `<name>_test.py`, built as `py_test` with
an explicit `size`, data passed as `$(location ...)` arguments
(`tools/sbom/BUILD.bazel`). They run on the host.
