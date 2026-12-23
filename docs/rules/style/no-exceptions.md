---
id: rule-no-exceptions
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.2
order: 190
layout: bullet
title: No exceptions
index: style
index_order: 270
index_with: std-optional-string-view
index_label: no exceptions
---

No exceptions: no `throw` or `catch`, `-fno-exceptions` throughout the build
(external source builds too), and a status dropped on purpose is
`.IgnoreError()`. A dependency that needs exceptions is listed with its reason
and the step that removes them. //tools/warnings:no_exceptions_test checks the
build flags.

<!-- background -->

**No exceptions** (0 `throw`/`catch`); a status dropped on purpose is
`.IgnoreError()` (15). russ approved `-fno-exceptions` throughout the
build on 2026-11-03: "Yes" to Main's recommendation (F471).
`.bazelrc` applies it to C++ in target and exec configurations,
including external source builds. Any dependency requiring exceptions
must be listed with its reason and the step that removes the exception;
no dependency is silently exempt.

The compiler check is `tools/warnings/no_exceptions_test.bzl`,
`_no_exceptions_test_impl`: replay the throwing library's compile action
and require Clang's exceptions-disabled diagnostic, not just any failure.
The fixture is manual so `bazel build //...` does not build invalid code.

[Clang's flag reference](
https://clang.llvm.org/docs/ClangCommandLineReference.html)
documents `-fexceptions` and `-fno-exceptions`.
[Bazel's command-line reference](
https://bazel.build/reference/command-line-reference)
documents `--cxxopt` for C++ sources and `--host_cxxopt` for exec tools.
Those global options avoid the warning filter's first-party-only scope.
The same reference documents `--per_file_copt` as a source regex filter
and `--features` as target-configuration feature selection; neither is
needed for this policy.
