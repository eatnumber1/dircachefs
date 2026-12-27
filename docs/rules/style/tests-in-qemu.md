---
id: rule-tests-in-qemu
kind: local
mechanized: none
audience: [author, style-review, correctness]
strength: rule
purpose: dcfs needs root and mounts file systems, so a bug could damage the machine, and a guest fixes the kernel version (russ, 2026-12-22: "Yes to your guess.").
who: [everyone]
applies_when: You add or run a test of dcfs.
section: 2
order: 40
layout: bullet
title: Every test runs in a QEMU guest
index: tests
index_order: 30
index_text: Every test of dcfs runs in a QEMU guest as root; only checks that need neither run on the host.
---

A dcfs test must run in a guest. A dcfs test must run as root. A host test
must not need root or a kernel.

<!-- background -->

Every test of dcfs runs in a QEMU guest as root: `qemu_cc_test` for GoogleTest
binaries, `qemu_test`/`qemu_test_matrix` for guest scripts; only checks that
need neither root nor a kernel run on the host. `host_tests_kernel_layer`
(`//tools/repo_shape:graph_test`) refuses a host test that links the source that
mounts FUSE.

**Every test of dcfs runs in a QEMU guest as root**: `qemu_cc_test` for
GoogleTest binaries, `qemu_test`/`qemu_test_matrix` for guest scripts
(`test/qemu/README.md`). Host-side tests need neither root nor a kernel
(Python, shell smoke tests of pinned tools, TLC, `//tools:format_test`).
