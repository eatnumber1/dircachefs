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

All code is in `namespace dcfs`, flat: no nested namespaces, with two
exceptions, `dcfs::syscalls` (its wrappers keep their libc names and so need
the qualifier) and `dcfs::sqlite3` (the SQLite wrapper layer). Call them as
`syscalls::open(...)` and `sqlite3::Connection`, never
`dcfs::syscalls::open` or `dcfs::sqlite3::Connection` and never with a
`using`. The other sub-namespaces (`cache`, `backing`, `testonly`, `events`,
`internal`) go: name things so that a flat `dcfs::` stays unambiguous (N1,
N2, N3, N5, N6). `backing` folds into `dcfs` as free functions (russ,
2026-10-07: no exception); only the three names that exist in both `cache`
and `backing` (`ParentOf`, `SetXattr`, `RemoveXattr`) get distinguishing
names (e.g. `BackingSetXattr`). A wrapper class is allowed only if the
clashes turn out to be more than those three and renaming reads worse.

Enforced by `tools/style_matchers/nested_dcfs_namespace.query`: a named
namespace inside `dcfs` other than `syscalls` and `sqlite3` is a finding of
`//tools:style_checks_test`, in `dcfs/`, `bench/`, `tools/`, `test/qemu/` and
the C++ of `third_party/`. An anonymous namespace stays legal. The sites that
existed when the check was switched on are in the shrink-only
`tools/style_checks_allow.txt`; each retired namespace takes its lines out.

Enforced by `tools/style_matchers/top_level_namespace.query` too: a named
namespace with no namespace around it that is not `dcfs` (also `inline`, a
reopened `std`, and one inside an `extern` block) is a finding of
`//tools:style_checks_test`, under the same paths. Not findings: anonymous
namespaces, namespace aliases (`namespace fs = std::filesystem;`) and the
empty `namespace absl {}` that `ABSL_FLAG` expands to. Its sites are in the
shrink-only `tools/style_checks_allow.txt` as well.
