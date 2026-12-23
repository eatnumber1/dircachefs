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

Every source file has an SPDX header on line 1 (line 2 after a shebang): ours is
`PolyForm-Noncommercial-1.0.0`; imported code keeps its licence and is listed in
`tools/third_party_files.txt`.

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

Two files of ours are not PolyForm alone. `test/qemu/cost_bpf.c` is
`MIT OR GPL-2.0` (russ's ruling of 2026-12-04, row F1380). The BPF
program calls `bpf_probe_read_kernel` and `bpf_probe_read_kernel_str`,
whose protos set `.gpl_only = true`
(`kernel/trace/bpf_trace.c:bpf_probe_read_kernel_proto` and
`kernel/trace/bpf_trace.c:bpf_probe_read_kernel_str_proto`, Linux v6.18,
the release tag of the guest's pinned series), so it loads only under a
licence string
that `license_is_gpl_compatible` (`include/linux/license.h`) accepts; its
loader declares `"Dual MIT/GPL"`, which this licence matches. It is test
code, never shipped in dcfs: it is listed in `tools/third_party_files.txt`
with role test-only, and the genrule that compiles it,
`//test/qemu:cost_bpf`, is `testonly`, so no shipped target can depend on
it.

`test/qemu/cost_bpf.h`, the wire layout that `cost_bpf.c` and its PolyForm
loader `test/qemu/cost_attribution_main.cc` both include, is tri-licensed
(russ, 2026-12-07, row F1412: "Header becomes tri licensed as MIT GPL-2.0
and PolyForm"). Its expression is
`MIT OR GPL-2.0 OR PolyForm-Noncommercial-1.0.0`, so a recipient may take it
under any of the three (Main's reading, recorded in the row). It is listed
with role test-only too.
