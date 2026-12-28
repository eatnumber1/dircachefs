# Stand-ins for the kernel's calls, proved against the kernel

A proof of dcfs's code (`tools/parser_proof`) ends at the system call: there a
stand-in, a few lines of C++, does to a small model of the thread what the
kernel does to the thread. The proof is worth what the stand-in is. Here each
stand-in is proved against the kernel's own code of the call.

So there are two proofs, which meet at the stand-in and share no module:

- `//tools/kernel_proof:credential_calls_SERIES_proof_test` links the stand-in
  and the kernel's code, so the module is under GPL-2.0-only;
- `//tools/parser_proof:run_as_caller_proof_test` links dcfs's `RunAsCaller`,
  its system call wrappers and the stand-in, so the module is under dcfs's own
  licence.

The stand-ins (`credential_calls.*`, `name_calls.*`, `sync_calls.*`,
`xattr_calls.*`, `attribute_calls.*`, `stat_calls.*`, `open_calls.*`,
`io_calls.*` and `space_calls.*`) are under either licence (russ, 2026-12-26:
"Let's prove the stand-ins like you suggest, dual-license those as GPL and
polyform, and then prove dcfs against the stand-ins"). They include nothing else
of the repository, and nothing of Abseil, so that the first proof has no code
that the GPL does not go with.

`linked_licences_kernel_test` here and `linked_licences_of_proofs_dcfs_test` in
`tools/parser_proof` read the source files linked into every module of their
package. The first fails on a file of dcfs beside the kernel's code, the second
on a file under the GPL alone beside dcfs's. A new package of proofs calls
`linked_licences_tests` (`tools/parser_proof/linked_licences.bzl`) too. A
module of the kernel's code is private to this package.

## What is proved

The seven calls of a switch to the caller and back: `setfsuid`, `setfsgid`,
`setgroups`, `getgroups`, `umask`, `capget` and `capset`, on each release that
the test guests run (6.12, 6.18 and the latest). `harness_credential_calls.cc`
says at its top what is proved of them and what is not.
`credential_calls.h` lists the bounds; a proof of dcfs proves that dcfs keeps to
them (`Require`).

A test for each call, `..._vacuity_CALL_test`, shows that the proof reaches it.
`plant_*_canary_test` are breaks that the proof must find, in the stand-ins and
in the kernel.

The calls on names: `renameat2`, `linkat`, `mknodat`, `mkdirat`, `symlinkat`,
`openat` with `O_CREAT`, and `unlinkat`, on the same releases and the kernel's
own ramfs. What two names hold before and after, the links of each object and
the answer are the stand-in's, or the kernel had no memory and nothing changed.
`harness_name_calls.cc` says what is proved, `name_calls.h` the bounds, and
`names.bzl` has the runs. The proofs of dcfs's requests have stubs of their own
for these calls, and `harness_name_steps.cc` and `harness_unlink_step.cc` in
`tools/parser_proof/proof_only` prove that those may do all that the stand-ins
do, within the bounds that each names.
`//test/qemu:kernel_facts_name_calls_test` does the same cases on ext4, xfs and
btrfs, and `RENAME_WHITEOUT` too, which ramfs does not have, and compares each
with the stand-in.

The calls that write out: `fsync`, `fdatasync`, `syncfs` and `sync_file_range`,
on the same releases, by one of two descriptors of a file. A write that nobody
waits for may fail before any step of a call and between them. The stand-ins
say which descriptor hears of it, from which call and how often, what is still
owed after the call, and that an answer of 0 means that every step was done.
`harness_sync_calls.cc` says what is proved, and `syncs.bzl` has the runs. The
proofs of dcfs's sync points have stubs of their own (`durable_stubs.cc`), and
`harness_sync_steps.cc` in `tools/parser_proof/proof_only` proves that those may
do all that the stand-ins of `syncfs` and `sync_file_range` do.

The calls on extended attributes: `getxattr`, `setxattr`, `removexattr` and
`listxattr`, on the same releases. The stand-ins say who may read and change a
name of each namespace, on which objects, which sizes and names are refused, and
the order in which the kernel looks. What a file system then does with an xattr
is the glue's, after the manual pages, and not proved.
`harness_xattr_calls.cc` says what is proved, and `xattrs.bzl` has the runs.
`harness_xattr_steps.cc` in `tools/parser_proof/proof_only` proves that the
stubs of dcfs's reads and changes of xattrs (`xattr_stubs.cc`,
`xattr_change_stubs.cc`) answer and leave what these do.

The calls that change attributes: `fchmodat2`, `fchownat`, `utimensat`,
`truncate` and `ftruncate`, on the same releases. The stand-ins say who may
change what, which set-id bits, capability and times go or change with it, and
which sizes are refused. The file system is one that changes attributes by the
kernel's common code. `harness_attribute_calls.cc` says what is proved, and
`attributes.bzl` has the runs. `harness_attribute_change.cc` in
`tools/parser_proof/proof_only` runs dcfs's own `SetAttrFd` on them, and proves
that a change through dcfs does what the caller's own call would.

`statx`, by a path and by a descriptor, on the same releases. The stand-in says
which flags and masks are refused, and what each part of the caller's
`struct statx` is. `harness_stat_calls.cc` says what is proved, and `stats.bzl`
has the runs. No proof of dcfs uses this stand-in yet either.

`openat` of what is there, without `O_CREAT` and `O_TMPFILE`, on the same
releases. The stand-in says who may open which object with which flags, what
`fcntl(2)` tells of the descriptor, and what the object's count of writers is
after. `harness_open_calls.cc` says what is proved, and `opens.bzl` has the
runs. No proof of dcfs uses this stand-in yet either.

`pread`, `pwrite` and `pwritev2` of a file, on the same releases. The stand-ins
say how many bytes go where, which are refused, how long the file is after, and
whether what was written is synced. `harness_io_calls.cc` says what is proved,
and `ios.bzl` has the runs. `harness_io_change.cc` in
`tools/parser_proof/proof_only` runs dcfs's own `ReadFile` and `WriteFile` on
them, and proves that they do what the program's own calls would.

`fallocate` and `copy_file_range`, on the same releases. The stand-ins say which
calls are refused, what the file system is asked for, how many bytes are copied
from where to where, and whether they are shared. `harness_space_calls.cc` says
what is proved, and `spaces.bzl` has the runs. `harness_space_change.cc` in
`tools/parser_proof/proof_only` runs dcfs's own `FallocateFd` and
`CopyFileRangeFd` on them, and proves the same of these.

## How the kernel's code is read

`kernel_bitcode.bzl` unpacks the kernel.org release, lays LKL's architecture
over it (`third_party/lkl/README.md`), and has the kernel's own build compile
the sources of the calls to LLVM's text. `kernel_glue.c` is compiled with them.
It has the entry to the calls, and stands in for what lies below them: the
allocator, which may refuse any allocation, and RCU, whose callbacks never run.

The calls on names need more (`names.bzl`, `name_glue.c`). Where the kernel uses
a pointer as a number, an edit of its source takes that out, and each says why
the call does the same without. So do those that take out branches on flags of
`openat` that decide nothing about names: each doubled the paths. The glue has
locks for one thread, and a mount that can be written. A pointer that is an
errno (`ERR_PTR`) is a pointer into an array that no file defines: compared with
the errnos one by one, as numbers, it took crux-llvm more than 15 GB.

The calls on extended attributes (`xattrs.bzl`, `xattr_glue.c`) end at the
permission bits, at the mount and at the file system's handlers, each of which
may refuse.

The calls that change attributes (`attributes.bzl`, `attribute_glue.c`) end at
the walk to a path, the permission bits, the mount, xattrs, the clock and the
file system, which may refuse. LKL has no swap, so an edit gives the kernel its
check for a file that is swapped to.

`statx` (`stats.bzl`, `stat_glue.c`) ends at the walk to a path, a block
device's own part and the file system, which may refuse.

`openat` (`opens.bzl`, `open_glue.c`) walks through the kernel's own code to an
object that is always found, and through its check of the permission bits. It
ends at the mount, the truncation and the file system, which may refuse. Its
options for crux-llvm are in `hash_consing.conf`.

The reads and writes (`ios.bzl`, `io_glue.c`) end at the pages: the file system
there makes the kernel's common checks of a write, takes or gives any part of
the bytes, and may refuse. `pwritev2` has a run for each choice of `RWF_APPEND`
and `RWF_NOAPPEND`: crux-llvm had no end on all at once.

`fallocate` and `copy_file_range` (`spaces.bzl`, `space_glue.c`) end at the file
system, which may refuse, share blocks or copy any part, and at the copy by a
read and a write. Each place of the two files and each way to copy has its run.
A copy within one file takes crux-llvm several minutes.

The calls that write out (`syncs.bzl`, `sync_glue.c`) end at the writing of a
file's pages, of an inode and of the disk: each such step may fail with any
error.

For these seven crux-llvm joins the paths again after each branch
(`--path-strategy=always-merge`). For the calls that write out, a condition of
the harness that is a branch costs more than the whole call, so it has none.

A variable that no source here defines stays without a value, and crux-llvm ends
with an error where the kernel reads it. So nothing is taken to be 0 that is
not. The memory that the allocator gives holds any bytes.

## Adding a call

1. Add its source to `CREDENTIAL_SOURCES` in `kernel_bitcode.bzl` or to
   `_SOURCES` in `names.bzl`, `syncs.bzl`, `xattrs.bzl`, `attributes.bzl`,
   `stats.bzl`, `opens.bzl`, `ios.bzl` or `spaces.bzl`, and its entry to the
   glue. A name that the link does not find is one that the proof reaches and
   nobody defines: crux-llvm says which.
2. Write the stand-in, with the kernel's function named above it, add the call
   to the harness, and plant a break of each of its rules in `BUILD.bazel`.
3. Use the stand-in in a proof of dcfs through a stub of the C library's
   function (`tools/parser_proof/proof_only/credential_stubs.cc`).

crux-llvm cannot use a pointer as a number, so code that hides bits in pointers
(the page cache, XArray) is out of reach: `sync_glue.c` stands in for the walk
over a file's pages.
