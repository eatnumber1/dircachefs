---
id: rule-spdx-licenses
kind: local
mechanized: [repo_shape:spdx_licenses]
audience: [author, style-review]
strength: rule
section: spdx-licenses
order: 10
layout: block
title: SPDX licenses
index: style
index_order: 580
index_text: Every file `spdx_wanted` selects has an SPDX header (step 7.8) naming an allowed licence; ours is `PolyForm-Noncommercial-1.0.0` (russ, 2026-11-18: "All code that I own in dcfs should be relicensed to PolyForm Noncommercial 1.0.0"), any other, MIT included, is listed in `tools/third_party_files.txt`.
---

The first line of a source file must be an SPDX header. The SPDX header of the
code of russ must name `PolyForm-Noncommercial-1.0.0`.
`tools/third_party_files.txt` must list each imported source file.

<!-- background -->

russ, 2026-11-18: "I confirm. All code that I own in dcfs should be relicensed
to PolyForm Noncommercial 1.0.0. Code we imported from elsewhere that I don't
own remains its original license."

`LICENSE` is PolyForm Noncommercial 1.0.0 with no other grant. The SPDX gate
covers `.cc .h .c .py .sh
.bzl .bazel .tla .java .tpl .sql .yml .yaml`, `BUILD`, `BUILD.bazel`,
`MODULE.bazel`, `.bazelrc`, `.clang-format`, `.clang-tidy` and
`test/qemu/guest/init`, minus fixtures and test data (`tools/repo_shape.py`,
`SPDX_*`). Every covered file has an SPDX header (step 7.8) on line 1 (line 2
after a shebang), naming a licence in `tools/licenses_allowed.txt`; every header
other than `PolyForm-Noncommercial-1.0.0`, MIT included, is listed in
`tools/third_party_files.txt` with a provenance. The gate reads a header's
whole licence expression (ids joined by `AND`, `OR` or `WITH`), and a file
whose expression has a GPL or LGPL id anywhere in it, inside parentheses
too, must have role test-only there.
