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

Python code must follow the Google Python style guide. Python code must not
use a library outside the standard library. A line of Python code must not
exceed 80 columns.

<!-- background -->

Google Python Style Guide, 80 columns; a formatter pinned through Bazel
joins `//tools:format_test` in phase 7. Python is host-side tooling and
tests, listed in `tools/repo_shape_python_files.txt` ([Python is
frozen](/docs/rules/style/freeze-python.md)). Python 3.12 from the hermetic
`rules_python` toolchain, standard library only.
