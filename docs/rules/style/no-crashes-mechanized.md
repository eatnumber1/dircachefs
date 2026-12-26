---
id: rule-no-crashes-mechanized
kind: local
mechanized: [//tools:banned_symbols_test, style_matcher:check_in_production]
audience: [author, style-review, correctness]
strength: rule
section: 1.6b
order: 40
layout: bullet
title: No intentional crashes, the checks
index: code
index_order: 430
index_with: backing-syscalls-only-in-backing
index_label: No intentional crashes: the checks
---

A shipped binary must not contain `abort`, `exit`, `__assert_fail` or
`std::terminate`.

<!-- background -->

**Mechanically** (25.9b): `tools/banned_symbols.txt` bans `abort`,
`exit`, `__assert_fail`, `std::terminate` and Abseil's fatal and
debug-fatal log messages (`CHECK*`, `LOG(FATAL)`, `DLOG(FATAL)`) in the
shipped binary. Abseil's headers put `__assert_fail` into first-party
objects, so those allow lines name the functions they cover (`via`). With
exceptions disabled, Abseil's `ThrowStd*` fallback references `abort`
and the prebuilt runtime still defines `std::terminate`; their allow
lines cover only that upstream object and the runtime, respectively.
`//tools:banned_symbols_test` checks the origins; a first-party call
remains a violation. `tools/style_matchers/check_in_production.query` (25.21)
reports a `CHECK`, `QCHECK`, `DCHECK`, `LOG(FATAL)`, `LOG(DFATAL)`,
`DLOG(FATAL)`, `ABSL_RAW_CHECK`, an `ABSL_RAW_LOG` or `LOG(LEVEL(...))`
whose severity is not INFO, WARNING or ERROR (or a choice between them),
`assert`, `abort`, `std::terminate`, `exit` or `quick_exit` (not a forked
child's `_exit`) in any file that is not `*_test.cc` or under
`testonly/`; its allowlist has no such site.

What production code may not use is in
[no intentional crashes](/docs/rules/style/no-intentional-crashes.md).
