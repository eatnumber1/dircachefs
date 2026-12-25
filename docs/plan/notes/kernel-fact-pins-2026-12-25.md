# Kernel facts the code rests on: a pin or a reason (F4066)

russ, 2026-12-24, by way of Main: "Yes, some sort of mechanical enforcement I
want". Row F3102 cited four kernel facts; two had no test, and its author,
its reader and Main passed over it. This is the proposal for the check
(step 1: nothing is built).

## The form

A comment block of a product source (`dcfs/`, `.cc .h .sql`, no test, nothing
under `testonly/`) that cites a kernel source file (`fs/`, `kernel/`, `mm/`,
`include/`, `net/`, `block/`, `security/`, ... `*.[ch]`) carries one of:

- `Pinned: Suite.Case` (one or more): each case exists, is a NATIVE case (it
  runs the fact without dcfs), and its target runs before a landing or, for
  another kernel or file system, every night. A name that is gone is
  refused: the comment that rests on a renamed or deleted fact test says so
  the day it goes.
- `Read, not pinned: WHAT` with WHAT not empty: what goes wrong if the kernel
  changes, or why nothing outside shows it. A block that only explains, and
  on which nothing rests, says `Read, not pinned: nothing rests on it`, and
  no reason is demanded: the comment itself explains, and the reader judges
  whether it is true. There is no third form.

russ, 2026-12-24: "If the kernel reference is helpful for understanding, I'd
like it to be there". So the check never makes a reference dearer to keep than
to drop, and its refusal says so: "keep the reference, and add
`Pinned: Suite.Case` or `Read, not pinned: WHAT`". No part of this proposal
deletes a
citation.

A block with neither is counted in a list that only shrinks, which starts at
today's blocks. Its refusal says: "keep the reference; add
`Pinned: Suite.Case` or `Read, not pinned: WHAT`".

## Today's numbers (scratch count on 1fc7e99d6, outside the tree)

- 261 comment blocks cite a kernel file, in 62 files (Main counted 260). The
  scope is `dcfs/*.cc *.h *.sql`, no `_test.cc`, no `testonly/`. A block is a
  run of `//` (or `--`, in SQL) lines, or one `/* */`.
- 29 name a test (Main: 27), in six forms: `kernel_facts_nfs_test`,
  `kernel_facts_test.cc: SuiteName`, `SetidFactsTest.NoChange...`, a bare file
  name, a whole suite, and another guest test's file name. No block has a
  `Pinned:` or `Read, not pinned:` line, so the list starts with all 261.
- 203 of the 261 name `path:symbol` for the kernel file; 58 name only the file.
- By risk (the words of the block): 93 are about writes, syncs, durability,
  crash or recovery; 86 about identity and lifetime (handles, inodes, lookup,
  rename, unlink, readdir, stale); 82 are the rest.
- 204 distinct keys (below); 30 keys are shared by two blocks or more, the most
  by eight.

## The block's key and the list

The key of a block is the sorted set of the kernel files and functions it
cites, `fs/fuse/dir.c:fuse_do_setattr fs/fuse/dir.c:create_new_link`, not a
count and not a line number. A block that moves (to another place of its file
or to another file) keeps its key, so it is no new block. A block is matched
to a row whose key holds all of its citations (a subset matches), so that
trimming a citation of a block never makes it new; a block with a citation no
row has is new, whatever left in the same commit.

The list, `tools/repo_shape_kernel_pins.txt`, one row per file and key:
`dcfs/file.cc | KEY | CLASS | COUNT`, the form of the other counted lists
(`# shrink-only: bar-count`), so that grows_tool sees a new row or a higher
count. For Product it is a worklist, printed by file with the cited function,
riskiest first: the class is `write`, `identity` or `other` (the rows are
ordered by class, then by file and line when the list is written). The check
tolerates a block whose key's total over the files is within the rows' total
for that key (a move across files), and refuses a key with no row and a count
above the rows'. A block that gets a form leaves its row (the count falls).

## Which cases are native: the build graph says it

russ, 2026-12-25: "Can't you use the build graph?" Neither a macro nor a
suffix nor a reading of bodies: what a test target cannot reach it cannot
run. A case is native if a test target that holds its source does not reach
dcfs in `//tools:test_graph`.

- The check finds the source file that defines `Suite.Case` (`TEST`,
  `TEST_F` or `TEST_P`; the file's text), the test targets that hold that file
  (a target's own srcs, or those of a library it links, through `deps` and
  `implementation_deps`), and wants one of them that does not reach dcfs AND
  runs, before a landing or every night, on every kernel we claim.
- "Reaches" follows every label edge of the graph, not only `deps`: the
  `rule-input` lines of the XML are every label a rule names (data, srcs,
  deps, an initramfs, a macro's attribute, an `env` value that is a label),
  so a daemon that gets into a guest through `data` or an image is reached.
- The forbidden set is named once, by label, in one file the check reads
  (`tools/kernel_fact_dcfs.txt`): `//dcfs:dir_cache_fs`, the daemon's
  binaries (`//dcfs:main` and the others the guests start), and the image
  that holds them. Our wrappers and small libraries (`//dcfs:syscalls`,
  `//dcfs:backing_syscalls`, `//dcfs/testonly:files`, ...) are not dcfs in
  this sense: they are no member of the set, and reaching them reaches
  nothing of it. A label of the set that is no longer in the graph is an
  error, so the set cannot go stale into silence.
- A fact in a file whose every target mounts dcfs is refused: "move it to a
  target without dcfs". Where a pinned case lives so, that target is split,
  into as few as there are (the dcfs cases and the native ones in two
  targets).
- What it finds today: Main's count on an older graph: of 48 kernel_facts
  targets 33 do not reach dcfs; the 15 that do are
  `kernel_facts_dead_mount_test`, `kernel_facts_fuse_test`,
  `kernel_facts_test_ext4` and its variants. Step 2 counts again on a fresh
  graph before anything is built, and says how many pinnable cases there are
  and which files would be split.

Of 536 cases in `test/qemu/guest/*_test.cc`, the words of dcfs
(`DcfsMount`, `MountSpec`, ...) are in 291 and not in 245 by a reading of the
text; the graph is the answer that cannot be hidden by a header or a fixture,
which is why it replaces that reading.

## Which target runs it

All the targets and their kernels are read from the graph and the nightly's
suites, so the graph half is C++, with `tools/ci_runners` (the one
supported_filesystems_test and unrun_exact_pins_test use). Whichever is
shorter: the form is in `tools/repo_shape.py` (comment blocks, keys, the list,
its upkeep: comment_lines, the citation regexes, known_counts and
compare_counts are there already); the graph half is a C++ test and reads
the `Pinned:` lines of the product sources itself. The form half alone is
Python, the graph half alone C++, and neither reads what the other does.

For each pinned case the C++ half finds the file, the targets, the targets
that do not reach dcfs, and for each kernel we claim, one of those that runs
before a landing (not manual) or every night (RunnerOf: the daily suite,
ci.yml's jobs and their tags). The kernels are the keys of
`KERNEL_RELEASES` in `test/env/kernel.bzl` (6_18, 6_12, latest), none spelt
anew; a target's kernel is the `//test/env:kernel_NAME` label of its data (the
default's `//test/env:kernel`). A pin that holds on 6.18 only is not a pin of
a fact that holds on every kernel. A fact that differs by kernel is one case
with both answers in it. A case that cannot run on a kernel (the feature is
not there) says so by the means the tree has, `expected_skips_by_kernel` of
kernel_facts_test (kernel_facts.bzl): the target names the case among its
expected skips for that kernel and the harness fails if it is not skipped
there or is skipped elsewhere. The C++ half takes a kernel on which the case
is an expected skip as declared, and no other; a `GTEST_SKIP` that no target
lists is no door.

Several blocks that cite one fact share a pin: `Pinned: Suite.Case`, bare,
repeated in each block, no explanation. A planted case shows it is enough.

## How many only explain

Read by hand, two samples of 29 blocks of the 261 ordered by file and line:
every ninth from the first, and every ninth from the fifth (58 blocks, 22 % of
them). Eight only explain: nothing in the code is right or wrong by what the
kernel does there. That is about 14 %, so some 30 of 261 (with a spread of
perhaps 15 to 50: it is a judgement, not a count). Three examples:

- The block of `dcfs/dir_cache_fs.cc` on the superblock's block size "(fs/stat.c:
  generic_fillattr), as the parent's": the citation says where the field comes
  from.
- The block of `dcfs/file_handle.h` on what a FileHandle is, as the kernel's
  `name_to_handle_at` makes one.
- The block of `dcfs/subvolume.h` on the bytes of a subvolume's uuid
  (`include/uapi/linux/btrfs.h: BTRFS_UUID_SIZE`).

Others of the eight: two blocks of `backing.cc`, one of `dir_cache_fs.cc`
and the head of `fuse_layout_facts_latest.cc`. Each keeps its citation
and gets `Read, not pinned: nothing rests on it`.

## Can a citation be dropped to be rid of a refusal?

Yes, and nothing in the tree could see it: a block with no kernel file in it
is out of the check's scope. The honest answer is to make it not worth doing,
and to notice it without refusing:

- Keeping the form is cheap: one line,
  `Read, not pinned: nothing rests on it`, no reason demanded. Dropping the
  citation costs the same line of
  editing and loses information, and the refusal says so.
- The row of a block that lost its kernel file is stale in the list, and the
  tools' message for it is information: "the block at FILE no longer cites
  KEY: delete its row (the reference helped a reader; if it still does, keep
  it)". That is the usual upkeep of a list that only shrinks, no new refusal.
- A line in the gate's output, not a refusal, can tell the author "this range
  removes N kernel citations from comments of product sources": the range
  checks (weakens, grows) read commits, so that is where it belongs, and it
  is the number only. My view: information, because a refusal there would be
  the dearer form for keeping a reference out of the list; the reader of the
  diff decides whether a removed citation is a loss.

## Planted cases of step 2, red first

Form (repo_shape): a block with no form (refused as new); `Read, not pinned:`
with nothing after it (refused); a block moved to another place of its file
(fine); a block moved to another file (fine); a block that trims a citation
(fine); a new block beside a removed one with another key (refused); two
blocks of one fact with the bare `Pinned: Suite.Case` (fine).

Graph (C++, on small graphs): a `Pinned:` of a case that does not exist; one
whose suite or case is renamed; a case in a file whose only target reaches
dcfs through a library; one that reaches it through `data`; one that reaches
it through an image or a macro's attribute; a target without dcfs that is
manual and which nobody runs; one kernel missing (refused naming it); a case
that is an expected skip on a kernel (fine) and one skipped there with nothing
listed (refused); a label of the forbidden set that is not in the graph
(error).
