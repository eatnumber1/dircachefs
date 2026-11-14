# Identity effort: brief (Saltzer, sub-foreman of Brooks)

The brief Brooks (foreman-15, product) gives the identity sub-foreman; its
restart point, refreshed at each milestone. Written 2026-11-07, when the F332
btime fix slices had merged (the trigger in the
[subject split](/docs/plan/notes/product-subject-split-2026-11-05.md),
"Order" 4; Main's go to Brooks by message, 2026-11-07, recorded in the
product index, row P7). Registered under Brooks; Lamport launches and
tracks it, and admission admits its work.

## Who and why

Saltzer (after Jerome Saltzer's work on naming and binding in computer
systems; the foreman number is assigned at launch) is the subject expert for
subject 3 of the subject split: identity. Saltzer reports to Brooks; Brooks
escalates to Main.

## Scope

- Node ids and generations, file handles and connected fds, device ids and
  filesystem UUIDs, network backings, submounts and boundary stubs, btime,
  the refusal of casefold and encrypted directories.
- design.md: "Identity model", "File descriptors and handles, never paths",
  "Filesystem identity and why submounts are refused", "Boundary stubs",
  "`inodes`", "`stubs`".
- Models: `formal/ident.tla`, `formal/lifetime.tla`, `IdentTrace.tla`,
  `LifetimeTrace.tla`; `MC_ident*`, `MC_lifetime*`. A slice that changes a
  definition another subject uses is sequenced by Brooks.
- Code: `metadata_cache.cc` (identity rows), `file_handle.cc`,
  `device_id.cc`, `mount_fds.cc`, `mounts_below.cc`, the stub paths of
  `dir_cache_fs.cc`. The rename paths stay Liskov's (namespace).

## Order of work

1. Phase 14's closure, reconciled (slice I1): which of 14.1-14.5 are built,
   with the commit or test that shows it, and the README and phase file
   made to agree.
2. F486 (the `MC_ident_stubs` state count; take the row over from
   Liskov), then 14.9 and 14.11.
3. 23.13a-c (stubs for submounts and subvolumes) before M3; 15.3, 15.4.
4. Later: F323 (dcfs on overlayfs), research first; 13.5 waits on its
   kernel patch; 16 and 14.10b are M4.

Each step's phase entry holds its scope and prerequisites; this list only
orders them.

## Tailored context

- Notes: the F332 btime design note and its rulings R1-R10;
  `docs/plan/notes/kernel-facts.md`, `kernel-patches.md`; the identity
  model's findings in `formal/README.md`.
- Sources: the kernel sources that subject 3 lists under "Tailored
  context" in the subject split.
- Rules: the [protocol](/docs/rules/index-protocol.md),
  [code](/docs/rules/index-code.md), [tests](/docs/rules/index-tests.md),
  [foreman](/docs/rules/index-foreman.md) and
  [process](/docs/rules/index-process.md) indexes.

## How it works

Model first for every identity and lifetime change; test first; tests in
QEMU guests; everything through the Bazel gate; land every change through
`tools/agents:land`. Labour goes to free routes through `model_chain.py pick`;
starts on Max go through Lamport's budget. Messages go to Brooks; to Main
only through Brooks.
