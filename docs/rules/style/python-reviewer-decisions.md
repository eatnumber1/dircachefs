---
id: rule-python-reviewer-decisions
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 5
order: 60
layout: bullet
title: Python reviewer decisions
index: style
index_order: 1070
index_with: adl-hooks-hidden-friends
---

A Python test must create a scratch directory with
`tempfile.TemporaryDirectory`. Python code must open a text file with
`encoding="utf-8"`. The name of a Python test file must end with `_test.py`.
A comment must cite a tip as `TotW #N`.

<!-- background -->

**Reviewer decisions from step 25.32:**
- **`tempfile.TemporaryDirectory` with cleanup** replaces `mkdtemp`: a test
  creates scratch trees with `tempfile.TemporaryDirectory()` and registers
  cleanup with `self.addCleanup(d.cleanup)`.
- **`encoding="utf-8"` in every `open()`**: text file I/O states the encoding
  explicitly, for both reading and writing.
- **`<name>_test.py`**: test filenames end with `_test.py`, never
  `test_<name>.py`.
- **Prose scans read whole files**: tools scanning text or prose for
  citations or patterns read each file whole (`f.read()`) and compute line
  numbers with `text.count("\n", 0, m.start()) + 1`, so citations wrapped
  across a line break are checked.
- **One `TotW #N` per cited tip**: citations of Abseil Tips of the Week use
  the canonical `TotW #N` form (bare `tips/N` is not accepted).
