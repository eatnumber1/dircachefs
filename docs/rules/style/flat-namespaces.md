---
id: rule-flat-namespaces
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
section: 1.3
order: 10
layout: block
title: Namespaces are flat
index: style
index_order: 290
index_text: Namespaces are flat (russ, 2026-10-07) and `dcfs` names are not qualified inside `dcfs` (russ, 2026-10-10).
---

Code of `bedrock/` must be in `namespace bedrock`. Code outside `bedrock/` must
be in `namespace dcfs`. Only the syscall wrappers and the SQLite wrappers may
use a nested namespace.

<!-- background -->

All code is in `namespace dcfs`, and the code of `bedrock/` in
`namespace bedrock`. Both are flat: no nested namespaces, with two
exceptions, `syscalls` (its wrappers keep their libc names and so need
the qualifier) and `bedrock::sqlite3` (the SQLite wrapper layer). Call them as
`syscalls::open(...)` and `sqlite3::Connection`, never
`bedrock::syscalls::open` or `bedrock::sqlite3::Connection` and never with a
`using`. The other sub-namespaces (`cache`, `backing`, `testonly`, `events`,
`internal`) go: name things so that a flat `dcfs::` stays unambiguous (N1,
N2, N3, N5, N6). `backing` folded into `dcfs` as free functions (russ,
2026-10-07: no exception) and is gone: `nested_dcfs_namespace` (below)
refuses it back, and `tools/style_checks_allow.txt` holds no line of it.
The syscall-shaped backing wrappers of
`bedrock/backing_syscalls.h` all take a `Backing` prefix, uniformly
(`BackingRead`, `BackingOpenat`, `BackingFsync`): every call site changes
anyway, and once the qualifier goes a generic wrapper name would bind silently
to a same-named member or test helper (`Write`, `Mount`), now and for every
future helper; the prefix keeps a backing call recognisable. The specific names
of `dcfs/backing.h` (`ResolveName`, `LookupOrPopulate`) stay, and only a
real clash there is renamed. No wrapper class (russ, 2026-12-16, asked "If
we rename the backing side, why won't all calls become BackingFoo?", answered
"Ok" to: the syscall-shaped wrappers of `backing_syscalls.h` take the
`Backing` prefix uniformly, `backing.h`'s specific names stay, only real
clashes are renamed, no wrapper class).

Enforced by `@bedrock//tools/style_matchers:nested_dcfs_namespace.query`: a
named namespace inside `dcfs` other than `syscalls` and `sqlite3` is a finding
of `//tools:style_checks_test`, in `dcfs/`, `bench/`, `tools/`, `test/qemu/` and
the C++ of `third_party/`. An anonymous namespace stays legal. The sites that
existed when the check was switched on are in the shrink-only
`tools/style_checks_allow.txt`; each retired namespace takes its lines out.

Enforced by `@bedrock//tools/style_matchers:top_level_namespace.query` too: a
named namespace with no namespace around it that is neither `dcfs` nor `bedrock`
(also `inline`, a reopened `std`, and one inside an `extern` block) is a finding
of `//tools:style_checks_test`, under the same paths. Not findings: anonymous
namespaces, namespace aliases (`namespace fs = std::filesystem;`) and the empty
`namespace absl {}` that `ABSL_FLAG` expands to. Its sites are in the
shrink-only `tools/style_checks_allow.txt` as well.
