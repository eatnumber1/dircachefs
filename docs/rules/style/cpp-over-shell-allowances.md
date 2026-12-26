---
id: rule-cpp-over-shell-allowances
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 4
order: 70
layout: bullet
title: C++ over shell, two allowances
index: style
index_order: 850
index_with: google-shell-applies
index_note: (russ, 2026-10-17)
---

A new test helper must use C++ instead of shell. A C++ test helper may run a
simple shell command.

<!-- background -->

**C++ over shell, with two allowances** (russ, 2026-10-17: shell has little
tooling and weak style enforcement, "we can do it in C++ with only a few
helper functions just fine ... and harder-to-measure things like style are
better developed in C++"). Host Python tools stay Python (russ agreed,
2026-10-17). A C++ test helper may shell out (`system("mount a b")`) where
that is significantly simpler: "Don't overcomplicate it too much." The
full port of the guest scripts is a later phase, timed at the
orchestrator's choice.
