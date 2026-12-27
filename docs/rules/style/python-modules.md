---
id: rule-python-modules
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 5
order: 20
layout: bullet
title: Python modules
index: style
index_order: 1050
index_with: adl-hooks-hidden-friends
---

The docstring of a Python module must state the purpose of the Python module.
A Python module must read a command line with `argparse`. The `main` function
of a Python module must return the exit code.

<!-- background -->

A module docstring says what the file does and its plan step
(`tools/repo_shape.py` has one); `argparse` for a command line; `main(argv)`
returns the exit code, called as `sys.exit(main(sys.argv[1:]))`.
