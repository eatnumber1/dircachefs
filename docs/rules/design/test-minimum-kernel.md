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
index_text: Test the minimum supported kernel and the newest; every kernel between two tested kernels is assumed to work (russ, 2026-10-18, 2026-12-16).
---

CI must run each guest test on the minimum supported kernel and the newest
stable kernel. An author may assume the support of a kernel in the range of
the tested kernels.

<!-- background -->

**Test against the minimum supported kernel.** The minimum supported kernel
is Linux 6.12 LTS (russ, 2026-10-18). Under the idea that the kernel is
backwards compatible, testing against the minimum should make it safe to
use dcfs with more recent kernels than we test with (russ, 2026-10-18).

**Kernels between two tested kernels are assumed to work.** When kernel X
and kernel Y are both tested, every kernel between X and Y is assumed to
work (russ, 2026-12-16; his words are in the commit that recorded this).
The tested kernels are the project's own builds from kernel.org, each a
test environment (`@bedrock//test/env:kernel.bzl`): 6.12 (the minimum), 6.18
(the default, every test) and the newest stable release (`latest`). The other
two run a variant of each guest test, in CI alone: the push set on every
push to main, every variant nightly (russ, 2026-12-22: "run only against
6.18 in normal development, and use CI to detect regressions against other
kernel versions"). So every release from 6.12 to the newest stable one is
covered by the assumption, 7.0 among them.

What makes the assumption checkable is that a kernel fact which changes
between X and Y is a test of its own on both sides: the kernel facts
tests run on each tested kernel and say what each kernel does, with the
release where the fact changes cited from the kernel's history (btrfs
`drop_caches` evicting metadata from 6.16; a checksummed btrfs O_DIRECT
write staying direct from 7.3). A kernel between X and Y is assumed to
behave as the tested kernel on its side of each such change. Its limit:
a change that appears in a release between two tested kernels and is
reverted before the later one is not seen by any test; so is a stable
backport into a tested series after its pin.

The kernel headers stay the sysroot's Debian trixie `linux-libc-dev` 6.12:
they match the 6.12 minimum by major.minor, and the UAPI is stable within a
series (russ, 2026-10-19: "Yes. Keep the Debian 6.12 headers.";
[kernel headers match the test
kernel](/docs/rules/style/kernel-headers-match-test-kernel.md)). The one
exception to the headers rule is `USER_NS_INIT_INO`, copied as the constant
`kInitUserNamespaceInode` in `bedrock/proc_status.cc` because the 6.12 headers
predate it (russ, 2026-10-18).
