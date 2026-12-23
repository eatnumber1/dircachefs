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

No new Python tool: a new tool is C++, and the Python that exists and its
tests may grow. A reviewer refuses a line added to
`tools/repo_shape_python_files.txt`, since a check sees only the tree;
repo_shape:python_frozen refuses a new file or target that is not listed.

<!-- background -->

**No new Python tool; the Python that exists may grow** (russ, 2026-10-25:
"Let's freeze the Python code in our repository. Existing tools can get new
Python code added, but no new tools can be written in any language other
than C++."). A new tool is C++ ([new tools are
C++](/docs/rules/style/cpp-over-shell.md)). **How to apply** (Main's
reading, 2026-11-14, not russ's words): its tests may grow too, and
`tools/repo_shape_python_files.txt` lists every tracked `.py` file outside
the unmodified carried copies (the project-owned Python under `third_party/`
included) and every `py_binary` and `py_library` target as of the freeze,
and only shrinks: a port that lands removes its lines. The check sees only
the tree, not its history: a line added to that list is a new tool, and a
reviewer refuses it (the history check is row F953). A new `.py` file fails
unless a listed file imports it, directly or through other files it lets in
(by path: a name that is only a standard-library module or an imported
symbol matches nothing), or it is a test of one (a `*_test.py` file or a
file under `testonly/`); a new test lets in only the test files it imports,
and a new `py_binary` or `py_library` fails, read from the parsed BUILD and
`.bzl` files. A missing list, a line twice in it and a file that does not
parse fail too. A research note's one-off script is C++ or is not checked
in.

**Why** (Main's reading of russ's words of 2026-10-25, not his): every new
Python tool is one more to port, and a list that only shrinks stops the set
from growing without porting what exists at once.
