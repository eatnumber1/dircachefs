---
id: rule-test-minimum-kernel
kind: local
mechanized: none
audience: [author, correctness]
strength: rule
section: test-minimum-kernel
order: 10
layout: bullet
title: Test minimum kernel
index: code
index_order: 60
index_text: Test against the minimum supported kernel, and keep our kernel headers matching the tested kernel (russ, 2026-10-18).
---

**Test against the minimum supported kernel.** The minimum supported kernel
is Linux 6.12 LTS (russ, 2026-10-18); 6.9 was the minimum until step 24.2
lands. Under the idea that the kernel is backwards compatible, testing
against the minimum should make it safe to use dcfs with more recent
kernels than we test with (russ, 2026-10-18). Planned for step 24.2
(Thursday 2026-10-22): the test kernel is Alpine v3.22's `linux-virt`
6.12.x, patch version floating. The kernel headers stay the sysroot's
Debian trixie `linux-libc-dev` 6.12: they match the 6.12 minimum by
major.minor, and the UAPI is stable within a series (russ, 2026-10-19:
"Yes. Keep the Debian 6.12 headers."; `docs/style.md`,
`rule-kernel-headers-match-test-kernel`). Until 24.2 lands, the test kernel
is 6.18 (v3.24) and 6.12 is not tested yet. The one exception to the
headers rule is the `USER_NS_INIT_INO` `#ifndef` block (russ, 2026-10-18).
