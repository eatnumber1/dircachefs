# F1131: what the pynfs slice holds and what it leaves out (2026-12-04)

The slice on branch `f1131-pynfs` holds the pynfs pin, the map of the
locking groups (`third_party/pynfs/README.md`), `baseline.txt`, the test list
`locking_tests.txt`, the differential runner (`pynfs_runner.cc`), its guest
image `//third_party/debian:rootfs_pynfs`, the thin guest script
`test/qemu/guest/pynfs.sh` and the single-guest target
`//test/qemu:pynfs_test`, which runs on one backing, ext4.

It holds no per-tier selection of tests (which codes run in presubmit and
which outside) and no shared cross-suite macro to run one. Those are the
foreman's (russ, 2026-11-28). The runner takes pynfs codes and flags as
arguments, so a later target names its own list against the same binary.
