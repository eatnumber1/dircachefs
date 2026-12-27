---
id: rule-propagate-with-macros
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.6
order: 40
layout: block
title: Propagate with the short Abseil macros
index: style
index_order: 370
index_with: error-handling-one-page
---

Code must forward an error with `RETURN_IF_ERROR` or `ASSIGN_OR_RETURN`. Code
must not use the `ABSL_` form of a status macro.

<!-- background -->

**Propagate with Abseil's macros, by their short names** (russ,
2026-10-10): `RETURN_IF_ERROR` and `ASSIGN_OR_RETURN`, which
`absl/status/status_macros.h` defines as aliases of `ABSL_RETURN_IF_ERROR`
and `ABSL_ASSIGN_OR_RETURN` when `ABSL_DEFINE_UNQUALIFIED_STATUS_MACROS`
is set; `@bedrock//bedrock:status` sets it as a Bazel `defines` so every dependent
gets it, and `bedrock/status.h` fails the build if it is missing (25.15).
Never the `ABSL_` form (25.17 swept the 835 uses on 2026-10-10; the
repo-shape rule `absl_prefixed_status_macros` keeps them out). The tree defines no propagation macros. Its
own macros are `RET_CHECK`, `RET_CHECK_EQ/NE/GT/OK` (`bedrock/ret_check.h`, 68
uses): they return a `kInternal` `StatusBuilder` and take `<<` context. Use
`RET_CHECK` where a `Status` can be returned. Where it cannot (a libfuse
callback, startup), a crash is still not the answer: the no-intentional-
crashes rule applies (1.6b; `CHECK`, `LOG(FATAL)`, `abort`
are out of production code, each needs russ's case-by-case approval). A
value its source guarantees gets no check at all (1.10a): dcfs's libfuse
callbacks (`fuse_ops.cc`, deleted with them) dereferenced the
`fuse_file_info` and userdata libfuse hands it, with a
comment saying where each comes from (25.9 had turned its 23
`CHECK_NE(ptr, nullptr)` into unreachable `RET_CHECK`s; 25.9b deleted
them). A failure a callback cannot return is handled in place, once:
`FuseRequest::ReplyNone` (FORGET has no reply to carry an error) refuses a
second reply and logs it. Never `assert`.
