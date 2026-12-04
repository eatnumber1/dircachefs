# Namespace effort: brief (Liskov, foreman-7, sub-foreman of Brooks)

The brief Brooks (foreman-15, product) gives the namespace sub-foreman; its
restart point, refreshed at each milestone. Written 2026-11-06, when the
product moratorium (row F297) had lifted
([subject split](/docs/plan/notes/product-subject-split-2026-11-05.md),
"Decisions" 6: Liskov becomes the namespace sub-foreman).

## Who and why

Liskov (foreman-7) ran the P6 rename trial and holds its context: the rename
design, the S1 and S7 models, the S3 and S4 tests and the F332 btime identity
model. That makes Liskov the subject expert for subject 1 of the
[subject split](/docs/plan/notes/product-subject-split-2026-11-05.md),
namespace and directory operations, and for identity (subject 3), which this
effort holds until identity gets its own sub-foreman (the split's "Order" 4).
russ, 2026-11-05: "We want subject matter experts and to use the subject
matter expertise to tailor the foreman's context to be good at that subject."
Liskov reports to Brooks; Brooks escalates to Main. The trial effort's index,
[trial](/docs/plan/efforts/trial/AGENTS.md), stays the record of the P6
slices; this effort carries them on.

## Scope

- What each namespace operation shows its caller, by the
  behave-like-the-backing contract: lookup, readdir and directory
  population, create, mkdir, unlink, rmdir, link, symlink, rename (with
  `RENAME_EXCHANGE`, `RENAME_NOREPLACE`, `RENAME_WHITEOUT`), dentries and
  negative entries. design.md: "Population policy", "`dentries`",
  "`directories`", "Completeness flags".
- Not the write-through protocol's ordering: namespace operations call the
  protocol, whose one owner is durability, Gray (foreman-17) (Main,
  2026-11-05). A change to a protocol rule goes to Gray through Brooks.
- Identity until its own sub-foreman: the F332 slices and the
  identity actions of the model.
- Models: the namespace modules of the split `formal/dcfs.tla`
  (`dcfs_ns_reads.tla`, `dcfs_ns_mutations.tla`; the chain is in
  `formal/README.md`, "Modules"); `MC_rename*`, `MC_rename2*`,
  `MC_long_names`; the planned `formal/Ideal.tla` of 12.16a. A slice that
  changes a definition another subject's module uses is sequenced by Brooks.
- Code: `dcfs/dir_cache_fs.cc` (`Rename`, `Unlink`, `Mkdir`, `Lookup`,
  `Readdir` and their helpers), the dentry tables of `metadata_cache.cc`.

## Order of work

1. The open slices: F332's last fix slice, S7 (the
   [btime design](/docs/plan/notes/btime-design-2026-11-02.md), section 6,
   item 7); then the P6 remainder: S6 (T3 crash cases, with Gray where a crash
   case touches the protocol), W (whiteout, row F321) and E (ENOSPC/EDQUOT
   during a rename, row F330). F332 S4 (`ce2ef9f27`) and S2 (`4a3068e4`) are
   merged, as are P6-S4, P6-S5 and F332 S0b and S1 (the
   [trial evidence packet](/docs/plan/notes/p6-trial-evidence-2026-11-04.md),
   section 1).
2. Rows F475 (R13 across directories), F487 (extra backing reads after a
   failed directory rename on xfs and btrfs), F134 (its dcfs findings), F160
   (the kernel fact behind `NotRefusedUnderTheLock`).
3. M1: 22.7 (streamed directory population). Then 12.9 (directory streams)
   and 12.16a's namespace operation slices, which Brooks sequences with the
   ideal-filesystem work.
4. Row F322 (the rename retry M1 and unlink retry U1 of the P6 design) when
   the multi-threading step, which Brooks holds after milestone M1, starts.

Each step's phase entry and each row hold their scope; this list only orders
them.

## Tailored context

- Notes: the P6 notes (the
  [design](/docs/plan/notes/p6-rename-tests-design-2026-10-31.md), the
  [S1 evidence](/docs/plan/notes/p6-s1-evidence-2026-11-01.md) and the later
  slices' evidence linked from the trial evidence packet, section 1);
  `docs/plan/notes/posix-contract-sources-2026-10-10.md`.
- Sources: the pinned kernel's rename locking and FUSE directory code, cited
  as the P6 design note cites them; `third_party/sibylfs` and
  `third_party/pjdfstest` for the contract; the rename failure history (the
  S4 xfs and btrfs extra reads, row F487).
- Rules: the [protocol](/docs/rules/index-protocol.md),
  [code](/docs/rules/index-code.md), [tests](/docs/rules/index-tests.md),
  [foreman](/docs/rules/index-foreman.md) and
  [process](/docs/rules/index-process.md) indexes.

## How it works

Model first for every namespace, identity and concurrency change; test first;
tests in QEMU guests; everything through the Bazel gate; land every change
through `tools/agents:land`. Labour goes to free routes through
`model_chain.py pick`. Messages go to Brooks with
`python3 -I tools/agents/tell.py Brooks MESSAGE` (Brooks is interactive;
[escalate to Main](/docs/rules/process/escalate-to-main.md) gives the
`SendMessage` fallback on exit 4 until every coordinator has restarted with
the live reader's hooks);
to Main only through Brooks.
