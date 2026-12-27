---
id: rule-shell-shellcheck
kind: law
source: shell#s6.1-shellcheck
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: shell
order: 23
title: ShellCheck
---

Google Shell Style Guide, [ShellCheck][guide].

[guide]: https://google.github.io/styleguide/shellguide.html#s6.1-shellcheck

Read the pinned copy with:

```bash
tools/bazel run //tools:google_section -- shell#s6.1-shellcheck
```
