---
id: rule-python-release-on-error
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
waits_for: [F1099]
section: 5
order: 45
layout: bullet
title: Python: with, finally or catch-all release
index: code
index_order: 216
index_text: In Python a function releases what it acquired in a `with`, a `finally`, or a handler that catches everything and re-raises; a release that only `except Exception` or a narrower handler reaches is a finding (Main's reading of russ's "Add the rule", 2026-11-18, message 677).
---

Python code must release a resource in a `with`, a `finally` or an `except
BaseException` handler.

<!-- background -->

**Python releases what it acquired in a `with`, a `finally` or a handler that
catches everything** (Python's terms for
[releasing on a function's own error paths](/docs/rules/style/release-on-own-error-paths.md);
Main, message 677: "in Python, try/finally or except-and-release"). The
release is in a `with` block, a `try`/`finally` (when success releases too),
or a handler that catches every exception, a bare `except:` or
`except BaseException:`, and re-raises. `except Exception:` is narrower: it
misses `KeyboardInterrupt`, `SystemExit` and `GeneratorExit`. So is any named
class, or a tuple without `BaseException`:
`except FileNotFoundError: self.proxy.stop(); raise` leaves the proxy running
on a `FileExistsError`. So the seed's narrowing of `except OSError` to
`except FileNotFoundError` around `self.proxy.stop()` is a finding (Main's
reading, message 677).

Mechanized: not yet. Row F1099 is a check for a release call under such a
narrower handler that then raises; it covers one shape of the rule, so
`mechanized:` stays `none` (`tools/rules_gen.py`), the rule stays in the
reviewer indexes, and this paragraph names the check once it is submitted.
