---
id: rule-tests-in-qemu
kind: local
mechanized: repo_shape:host_tests_kernel_layer
audience: [author, style-review, correctness]
strength: rule
section: 2
order: 40
layout: bullet
title: Every test runs in a QEMU guest
index: tests
index_order: 30
index_text: Every test of dcfs runs in a QEMU guest as root; only checks that need neither run on the host.
---

**Every test of dcfs runs in a QEMU guest as root**: `qemu_cc_test` for
GoogleTest binaries, `qemu_test`/`qemu_test_matrix` for guest scripts
(`test/qemu/README.md`). Host-side tests need neither root nor a kernel
(Python, shell smoke tests of pinned tools, TLC, `//tools:format_test`).
