---
id: rule-one-copy-of-each-library
kind: local
mechanized: repo_shape:one_copy_of_each_library
audience: [author, style-review]
strength: rule
section: one-copy-of-each-library
order: 100
layout: bullet
title: One copy of each library
index: style
index_order: 575
index_text: One copy of each library, at most (russ, 2026-10-24: "Our repository should have at most one copy of any library, to avoid diamond dependency problems like this"); it covers what the repository links or loads.
index_label: style 3
---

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
