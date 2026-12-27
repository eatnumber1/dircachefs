---
id: rule-freeze-python
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 5
order: 70
layout: bullet
title: Python is frozen
index: style
index_order: 645
index_text: Python is frozen: no new Python tool, existing tools may grow (russ, 2026-10-25); by Main's reading, a list of the Python files only shrinks as ports land.
---

An author must not add a Python tool. An existing Python tool may grow.

<!-- background -->

**No new Python tool; the Python that exists may grow** (russ, 2026-10-25:
"Let's freeze the Python code in our repository. Existing tools can get new
Python code added, but no new tools can be written in any language other
than C++."). A new tool is C++ ([new tools are
C++](/docs/rules/style/cpp-over-shell.md)). **How to apply** (Main's
reading, 2026-11-14, not russ's words): `tools/repo_shape_python_files.txt`
lists every `.py` file outside the unmodified carried copies (the project-owned
Python under `third_party/` included) and every `py_binary` and `py_library`
target, and only shrinks: a port that lands removes its lines. A tool grows in
the files that it has. `//tools/repo_shape` (`python_frozen`) refuses a `.py`
file or a target that the list does not have, and a line for one that is gone.
It sees only the tree, not its history: a line that is added needs a `Grows`
line in its commit. `python_parses` of `tools/repo_shape.py` refuses a file
of the list that does not parse. A research note's one-off script is C++ or is not checked
in.

**Why** (Main's reading of russ's words of 2026-10-25, not his): every new
Python tool is one more to port, and a list that only shrinks stops the set
from growing without porting what exists at once.
