---
id: rule-fakes-not-mocks
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
section: 2
order: 110
layout: bullet
title: Fakes, not mocks
index: tests
index_order: 80
index_text: Fakes, not mocks; test-only code lives in `*_test.cc` or `testonly/`, and syscall fault injection uses link-time `--wrap` fakes.
---

A test must use a fake instead of a mock. A `--wrap` fake must have a single
test target.

<!-- background -->

**Fakes, not mocks**: no `MOCK_METHOD` (0 uses; matchers are fine). A
dependency is injected and a small fake stands in (`ProtocolEvents`,
`FakeChannel` in `fuse_request_channel_test.cc`). Syscall faults are
link-time `-Wl,--wrap=<symbol>` fakes in a test target of their own, so
the wrap affects no other test (`dcfs/BUILD.bazel:225-246`).
