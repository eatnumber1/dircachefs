---
id: rule-one-copy-of-each-library
kind: local
mechanized: none
audience: [author, style-review]
strength: rule
waits_for: [F432, F468]
section: one-copy-of-each-library
order: 100
layout: bullet
title: One copy of each library
index: style
index_order: 575
index_text: One copy of each library, at most (russ, 2026-10-24: "Our repository should have at most one copy of any library, to avoid diamond dependency problems like this"); it covers what the repository links or loads.
index_label: style 3
---

The repository has at most one copy of any library it links or loads
(repo_shape:one_copy_of_each_library refuses a second without a row in
`tools/repo_shape_one_copy.txt`), and one ABI: each library in a linked binary
is compiled once, from source, against the one libc++ with the same
ABI-relevant settings (libc++ ABI version and hardening, `-fno-exceptions`,
RTTI, `-funsigned-char`, `LLVM_ENABLE_ABI_BREAKING_CHECKS`, `NDEBUG`,
`-fPIC`); only the toolchain's own runtimes are prebuilt. No check enforces
the ABI part yet (F432): review does.

<!-- background -->

The repository has at most one copy of any library, to avoid diamond
dependency problems (russ, 2026-10-24: "Our repository should have at most
one copy of any library, to avoid diamond dependency problems like this").
The rule covers libraries the repository links or loads; guest userlands
and host tools are outside it until the repository links against them
(russ, 2026-10-24: "Linked/loaded only, however if we start linking against
something that we already use without linking (LLVM is today's example),
then the rule starts applying to the dependency.").

`repo_shape.one_copy_of_each_library` counts the providers of each
library: the modules `MODULE.bazel.lock` selects (transitive ones too), the
`http_archive` and `http_file` pins of `MODULE.bazel`, the toolchain tarball
and its Debian source packages, and what a provider bundles (Tcl's own zlib).
Every pin has a row in `tools/repo_shape_libraries.txt` that says which
library it supplies and whether it is linked or outside; a library with more
than one linked provider needs a row in `tools/repo_shape_one_copy.txt` with
its reason and the open row or plan step that removes the copy, and the list
only shrinks.

One copy means one ABI too (russ, 2026-11-02: "it's not just API issues that
the one version rule enforces, it's ABI issues too. So two compiles of the
same version of LLVM against two different libc++'es can still produce
different binary libraries which still cause an issue when used together.").
Within a linked binary each library is compiled once, from source, by the
toolchain, against the one libc++, with one set of ABI-relevant settings:

- the libc++ ABI version and hardening mode;
- `-fno-exceptions` (russ, 2026-11-03: "Yes" to the recommendation of F471;
  the build sets it for every target, tools/warnings/no_exceptions_test.bzl)
  and RTTI;
- `-funsigned-char` (russ, 2026-11-03: "Yes" to the recommendation of F468;
  pending: the runtime moves in the same step as the libc++-from-source
  change, so until that lands the check carries it as pending with row F468
  as its reason);
- `LLVM_ENABLE_ABI_BREAKING_CHECKS` and `NDEBUG` across all LLVM libraries;
- `-fPIC` where it matters.

The only prebuilt objects allowed are the toolchain's own runtimes (libc++,
libc++abi, libunwind and the compiler-rt builtins). The check that fails a
prebuilt `.a`, `.so` or `.o` and a mixed-setting link in any linked binary
(every `cc_binary` and `cc_test`, not only dcfs's closure) is F432, and
`mechanized:` names it when it lands; until then this paragraph is reviewed,
not enforced.
