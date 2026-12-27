---
id: rule-cpp-over-shell
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 4
order: 10
layout: block
title: Minimize shell; new tools are C++
index: style
index_order: 600
index_text: Minimize shell: new tools are C++ (russ, 2026-10-11/17); host scripts are bash and guest scripts busybox sh.
---

An author must write a new tool, a new test or a new check in C++. When a check
refuses a shell change, the author must rewrite the shell in C++. The shell ban
must not decide a design.

<!-- background -->

**Minimize shell; new tools are C++** (russ, 2026-10-11: "We've got
quite a few tools written in shell. I'd prefer they be in C++ since we
don't have good style or tooling built around shell code. You don't have
to ban shell, but let's minimize its use."). Today the tree holds about
26,000 lines of shell against 11,000 of Python, most of it the QEMU
guest test scripts (113 files under test/qemu) and the host-side
`sh_test`s. The rule: a new tool, test or check is written in C++ (a
`cc_binary`/`cc_test`, with the style checks, clang-tidy, the matchers
and coverage that shell will never have), except that an existing Python
tool and its tests may grow ([Python is
frozen](/docs/rules/style/freeze-python.md)); shell is for what must be
shell (the guest's `init` before anything else exists, a CI job's thin
wrapper that invokes Bazel, a one-line `genrule` command) and is kept to
the minimum that does that. Existing shell is converted as it is touched,
and in bulk by 26.18 (the guest tests as googletest binaries with
structured output) and its host-side counterpart for the `sh_test`s.
Python remains for build-graph tooling that reads and writes text
(repo_shape, sbom, the style checks' comparison), where C++ would add
more than it checks; russ's preference between Python and C++ there is
still C++ where a tool grows past a page.

**The ban is never a reason to design around it** (russ, 2026-11-01: "The
ban on more shell is never reason to design around it. The ban is there to
force rewrites into C++, not change design decisions to avoid existing
shell."). When this ratchet blocks a change, the change rewrites the shell
it touches into C++, as much as it needs, and the design is chosen on its
merits: "needs less shell" counts neither for a design nor against it.

**A step of a CI workflow runs one shell statement** (russ, 2026-12-26, on
what may stay shell: single statements in CI and in Bazel rules, "no semicolon
allowed"; `&&`, `||` and pipes are taken the same way).
`//tools/ci_workflow:ci_workflow_test` refuses a new step of several, and
`tools/ci_workflow/shell_steps.txt` lists the ones that are left. The same
holds for the command of a genrule, and no rule runs a script by `run_shell`:
`//tools:genrule_shell_test`, with `tools/genrule_shell.txt`.
