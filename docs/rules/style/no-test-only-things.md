---
id: rule-no-test-only-things
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 8
order: 10
layout: block
title: No test-only things in production code
index: style
index_order: 700
index_text: No test-only things in production code (russ, 2026-10-09), and no test peers.
---

Production code must not contain a test-only feature. When a test needs a knob,
the knob must be a documented feature with a production default.

<!-- background -->

russ, 2026-10-09: "don't add test-only things to prod code. If a test needs
a knob in the prod code, make that knob a real feature of the class /
method. There should be zero `// only use in tests` style comments." This is
stronger than `AGENTS.md`'s "test-only code never lives in production
files": a seam a test needs (an injected clock, an observer, a fault point,
a size limit) is designed, named and documented as a feature of the class,
with its production default, and nothing in production code says it exists
for tests.

- **The pattern.** Constructor injection of an interface that has a
  production implementation (`Context::now`, `Context::interrupts`,
  `SessionLoop`'s callbacks); options with production defaults
  (`FillGuards::max_touched`); observers such as `ProtocolEvents`, whose
  default is a no-op that the daemon runs with and that the trace tests and
  the formal-verification builds replace. russ: "Some fakes are meant to be
  used in production (such as the no-op trace logger that we use in tests
  for formal verification)." A no-op default that production runs is the
  pattern, not a violation. Fault injection is link-time (`-Wl,--wrap`) and
  needs no seam at all.
- **The anti-pattern.** A method, flag, branch, accessor, friend or comment
  whose only reason is a test: `ErrnoNameTable()` (only tests read it; step
  25.7 removed it), a `...ForTest` or `..._for_test` name, "only in tests",
  "so that a test can". Describe a seam by what it does in production
  ("the bound trades memory against how often a prune happens"), never by
  who calls it.
- **Enforced** by `tools/repo_shape.py` (`no_test_only_comments`, run by
  `//tools:repo_shape_test` over `dcfs/` and `bench/` minus `*_test.cc` and
  `testonly/`): a comment that gives tests as the reason for code
  (`only in/for/by tests`, `for (the) tests`, `test-only`, `for testing`,
  `so (that) a test can`, `a test that`) or a `ForTest`/`_for_test` name
  fails the build. Sentences about the suite itself ("the test suite", "the
  testonly builds") pass. An allowlist entry (`TEST_REASON_ALLOWLIST`) needs
  a reason; there are none. The check cannot see a seam with a neutral
  name: the reviewer asks of every new knob "what does this do in
  production?".
