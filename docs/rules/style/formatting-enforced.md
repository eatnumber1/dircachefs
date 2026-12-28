---
id: rule-formatting-enforced
kind: local
mechanized: //tools:format_test
audience: [author, style-review]
strength: rule
section: 1.1
order: 10
layout: bullet
title: Formatting is enforced and is Google's
index: style
index_order: 40
index_text: Format with the repository's `.clang-format`; clang-tidy and the matchers (its custom checks) run on our code and their findings are errors.
---

`tools/bazel run //tools:format` must format each C file, each C++ file and
each Bazel file. `.clang-format` must match the Google style with
`PointerAlignment: Right`.

<!-- background -->

**Formatting is enforced, not requested, and it is Google's, with one
kept deviation.** `.clang-format` is `BasedOnStyle: Google` plus
`PointerAlignment: Right` (with `DerivePointerAlignment: false`, which it
needs) and nothing else (russ, 2026-10-11: "When we do a codebase-wide
reformat, I want Google's format rules to apply", then "keep the
PointerAlignment: Right"); so pointers stay `int *p`. The pinned LLVM's
clang-format runs behind `tools/bazel run //tools:format` and a `small`
`//tools:format_test` checks every tracked C/C++ file in `--dry-run
-Werror` mode. The same command runs the buildifier that bedrock pins
(`@bedrock//format:buildifier`) on the Bazel files, and the same test checks
them with `-mode=check`, but for those of `test/non_root_module`, a module of
its own. No test runs shfmt or shellcheck on shell: russ dropped that part of
7.6b (2026-12-28). The one-time reformat is one commit, listed in
`.git-blame-ignore-revs`, made when no lane holds an unmerged code branch, since
it touches most lines.
