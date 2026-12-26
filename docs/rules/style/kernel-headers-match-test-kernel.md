---
id: rule-kernel-headers-match-test-kernel
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.1
order: 80
layout: bullet
title: Kernel headers match the tested kernel
index: style
index_order: 90
index_with: include-what-you-use
index_label: style 1.1 (russ, 2026-10-18)
index_note: (its one exception: the `USER_NS_INIT_INO` `#ifndef` block, russ 2026-10-18)
---

The version of the kernel headers must be the version of the minimum
supported kernel.

<!-- background -->

**Kernel headers match the tested kernel.** If our kernel headers are out of
date, then we need to upgrade them. We should be using the kernel headers for
the kernel version we test against. The toolchain sysroot's kernel UAPI
headers are the tested kernel's: Debian trixie's linux-libc-dev 6.12, kept
for the 6.12 test kernel by major.minor (russ, 2026-10-19: "Yes. Keep the
Debian 6.12 headers."); a missing UAPI
definition is fixed by upgrading the headers, never by pasting a constant.
This strengthens rule-no-uapi-copies. One exception, granted by russ
(2026-10-18): the `USER_NS_INIT_INO` definition in `bedrock/proc_status.cc`,
written as an `#ifndef USER_NS_INIT_INO` block, because the 6.12 headers
lack it and raising the minimum for one constant is not worth it.
