---
id: rule-kernel-pin-major-minor
kind: local
mechanized: none
audience: [author, correctness]
strength: rule
section: kernel-pin-major-minor
order: 10
layout: bullet
title: Kernel pin major minor
index: code
index_order: 70
index_text: Pin the test kernel by major.minor and let the patch version float; no from-source kernel build (russ, 2026-10-18).
---

**Pin the test kernel by major.minor; let the patch version float** (russ,
2026-10-18: "if the Alpine precompiled kernels float with their patch
version, and a pinned one won't be available long-term, I don't want to
switch to compiling the kernel ourselves. We can change the pin, but when
we do we'll pin to a major+minor, and let the patch version float."). The
test kernel is Alpine's `linux-virt`, pinned by its branch's series (6.18
today, branch v3.24). There is no from-source kernel build; step 3.2 stays
retired. Lanes' kernel versions may diverge; the 150G disk-cache cap covers
that (russ, 2026-10-18: "as long as the bazel build cache is large enough
to handle that, I'm ok with it").
