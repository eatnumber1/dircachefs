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

A module docstring says what the file does and its plan step
(`tools/sbom/sbom.py:1`); `argparse` for a command line; `main(argv)`
returns the exit code, called as `sys.exit(main(sys.argv[1:]))`.
