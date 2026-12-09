<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# The F1073 header sweep's lists (row F1073)

The four files in `f1073-header-sweep/data/` are the outputs of the header
sweep of row F1073, slice (b), on branch relicense-fresh (2026-12-02, on
main at 73662f929). They are data, not captures, and carry no capture
header. All four were added under `f1073-header-sweep/captures/` by the
commit "F1073: relicense our files' SPDX headers to
PolyForm-Noncommercial-1.0.0", the sweep commit, and moved unchanged to
`data/` by "process: F1073: cite rows, not messages, and the ledger rule's
title". This note names commits by subject, since the branch is rebased
before it lands. Three of the files, `excluded.txt`, `candidates.txt` and
`changed.txt`, were written by the `>` redirections of the command that
the sweep commit quotes in its body. No record says how `left.txt` was
made; the grep given below reproduces it.

- `excluded.txt`: the paths of `tools/third_party_files.txt` and the
  `unmodified` or `modified` rows of `tools/carried_copies.txt`, which the
  sweep leaves alone (6 paths).
- `candidates.txt`: every tracked text file that holds
  `SPDX-License-Identifier: MIT`, less the excluded paths (1,570 files).
- `changed.txt`: the files the sweep changed, `git diff --name-only` after
  it ran (1,566 files).
- `left.txt`: the candidates the sweep did not change (4 files). Run in
  `data/`,

  ```bash
  grep -vxF -f changed.txt candidates.txt
  ```

  gives the same four lines; the sweep commit's body does not quote the
  command that made it. The four are `docs/licenses.md`, which
  `tools/rules_gen.py` writes, and three records under `docs/plan/` that
  carry no SPDX header of their own and quote
  `SPDX-License-Identifier: MIT` only in their text (a quoted commit
  subject, prose, the quoted contents of files), so the sweep had no
  header line to change.

They were first committed under `captures/` and moved here because a file
there must be a capture with its header
(`docs/rules/process/evidence-from-captures.md`, "The capture").

These lists cover the first sweep only. On 2026-12-04, with the branch
rebased onto main, the same command relicensed the 15 files main had
added since 73662f929, in "F1073: relicense the headers main added since
the sweep"; that commit's body gives its counts, and its lists were not
committed. On 2026-12-07, rebased again, the branch relicensed four more
files main had added with an MIT header, in "F1073: relicense four files
main added since the base": `test/qemu/guest/backing_probes.cc`,
`test/qemu/guest/backing_probes.h`,
`test/qemu/guest/per_open_flags_test.cc` and
`tools/agents/testonly/test_shards.py`. On 2026-12-08, rebased onto
d32706de9, it relicensed one more file main had added with an MIT
header, in "F1073: test/qemu: relicense a header main added since the
rebase": `test/qemu/guest/kernel_facts_btrfs_dio_test.cc`.
