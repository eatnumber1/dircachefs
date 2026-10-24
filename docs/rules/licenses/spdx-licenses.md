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
index_text: Every file we wrote has an SPDX header (step 7.8) naming an allowed licence; a non-MIT one is listed in `tools/third_party_files.txt`.
---

`LICENSE` is MIT with no other grant. The SPDX gate covers `.cc .h .c .py .sh
.bzl .bazel .tla .java .tpl .sql .yml .yaml`, `BUILD`, `BUILD.bazel`,
`MODULE.bazel`, `.bazelrc`, `.clang-format`, `.clang-tidy` and
`test/qemu/guest/init`, minus fixtures and test data (`tools/repo_shape.py`,
`SPDX_*`). Every covered file has an SPDX header (step 7.8) on line 1 (line 2
after a shebang), naming a licence in `tools/licenses_allowed.txt`; every
non-MIT header is listed in `tools/third_party_files.txt` with a provenance.
