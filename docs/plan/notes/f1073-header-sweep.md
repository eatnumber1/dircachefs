<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# The F1073 header sweep's lists (row F1073)

The four files in `f1073-header-sweep/data/` are the outputs of the header
sweep of row F1073, slice (b), on branch relicense-fresh (2026-12-02, on
main at 73662f929). They are data, not captures, and carry no capture
header. Three of them, `excluded.txt`, `candidates.txt` and
`changed.txt`, were written under `f1073-header-sweep/captures/` by the
`>` redirections of the command that the commit "F1073: relicense our
files' SPDX headers to PolyForm-Noncommercial-1.0.0" quotes in its body,
and were since moved to `data/`; the fourth, `left.txt`, was written by
the grep given below.

- `excluded.txt`: the paths of `tools/third_party_files.txt` and the
  `unmodified` or `modified` rows of `tools/carried_copies.txt`, which the
  sweep leaves alone (6 paths).
- `candidates.txt`: every tracked text file that holds
  `SPDX-License-Identifier: MIT`, less the excluded paths (1,570 files).
- `changed.txt`: the files the sweep changed, `git diff --name-only` after
  it ran (1,566 files).
- `left.txt`: the candidates the sweep did not change (4 files), the
  output of

  ```bash
  grep -vxF -f changed.txt candidates.txt
  ```

  run in `data/`; the sweep's worker wrote it with that command, which the
  commit's body does not quote. The four are `docs/licenses.md`, which
  `tools/rules_gen.py` writes, and three records under `docs/plan/` that
  carry no SPDX header of their own and quote
  `SPDX-License-Identifier: MIT` only in their text (a quoted commit
  subject, prose, the quoted contents of files), so the sweep had no
  header line to change.

They were first committed under `captures/` and moved here because a file
there must be a capture with its header
(`docs/rules/process/evidence-from-captures.md`, "The capture").
