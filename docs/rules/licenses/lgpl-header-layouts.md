---
id: rule-lgpl-header-layouts
kind: local
mechanized: [//tools/licence_use:tree_test]
audience: [author, style-review, correctness]
strength: rule
section: gpl-no-linking
order: 15
layout: block
title: From a header under the LGPL, only what its licence leaves unrestricted
index: style
index_order: 587
index_text: The shipped binary uses of a header under the LGPL only layouts, numbers, and macros and inline functions of ten lines or less (LGPL 2.1, section 5; russ, 2026-12-26: "as long as it conforms to the LGPL's unrestricted clause, I'm ok allowing any use of it"); `//tools/licence_use:tree_test` reads each source that includes such a header.
---

A shipped binary may use an LGPL header only for a layout, a number, a short
macro or a short inline function. An author must not patch or copy an LGPL
header. Code must not use a GPL header.

<!-- background -->

**Of a header under the LGPL, the shipped binary uses only what the licence
leaves unrestricted**: structure layouts, numbers, and macros and inline
functions of ten lines or less, the short ones (russ, 2026-12-26: "as long as it conforms to the
LGPL's unrestricted clause, I'm ok allowing any use of it"). The header is used
as published: it is not patched, and nothing it defines is copied into the
repository. A header under the GPL is not included at all.

russ, 2026-12-26: "I want a careful reading of LGPL 2.1 and a mechanical
enforcement to ensure we conform", and "Any header that includes an LGPL license
notice at the top gets checked". The first such header is xfsprogs'
`<xfs/xfs_fs.h>`, for the generation of an inode on XFS.

**What the licence says** (LGPL 2.1, section 5; the text is glibc's
`COPYING.LIB`, which the release carries). A program that uses a header of the
library and is not linked with the library is covered by this paragraph: "If
such an object file uses only numerical parameters, data structure layouts and
accessors, and small macros and small inline functions (ten lines or less in
length), then the use of the object file is unrestricted, regardless of whether
it is legally a derivative work." So nothing is owed for such a use: no notice,
no source and no term of dcfs's own licence. The licence does not say how lines
are counted, nor whether the ten lines limit macros too; the check takes the
strict reading of both, and counts a function from its return type to its
closing brace.

**What would leave it**, and what stops each:

- *Longer code of a header.* A `static inline` function that is inlined leaves
  no symbol, so the binary cannot show it. `//tools/licence_use:header_uses`
  reads every C++ source of ours that `//dcfs:main` is built from, with Clang
  and the build's flags. It finds the headers by the notice at their top,
  wherever they come from, the sysroot included, and lists what the source uses
  of each, also through a macro and through another function of the header.
- *A header under the GPL*, whose text has no such paragraph: `<xfs/xfs.h>`
  includes `xfs_types.h`, which is one. The same reading refuses it.
- *A linked library.* An executable that holds a portion of the library is under
  section 6, which asks for its notice, its licence text, what is needed to link
  it again, and terms that permit changes and reverse engineering
  ([No AGPL, GPL or LGPL is linked](/docs/rules/licenses/gpl-no-linking.md)). A
  function that a header only declares is refused, as is an LGPL notice on a
  source of the binary, or on a header whose repository gives the binary a
  source to compile. The header needs a target that holds it alone, exempt by
  name in `tools/licenses.json`, as `@xfsprogs//:xfs_fs_header` is:
  `//tools:gpl_link_test` refuses the rest of its repository.
- *A copy or a published change.* Section 2 lets a portion of the library,
  "either verbatim or with modifications", be published only as a library
  "licensed at no charge to all third parties under the terms of this License",
  which PolyForm Noncommercial is not. The test refuses a patch of the header's
  archive, and a file of the repository that defines a structure, a macro or a
  function by a name that the header defines. A copy under other names is the
  reviewer's to see.

glibc's own headers are left out: glibc is linked, dynamically, which section 6b
allows, and `//tools:shipped_glibc_test` shows that it is.

This is a reading and no legal advice. It takes a header that states the licence
on one line, for a kernel interface, to be "a header file that is part of the
Library".
