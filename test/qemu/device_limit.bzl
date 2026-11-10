# SPDX-License-Identifier: MIT
"""Targets that need more than four virtio-mmio devices, and how many.

A microvm guest has four usable virtio-mmio slots (refusals.bzl:
device_refusal); qemu_test and qemu_cc_test refuse a target over four unless
it is listed here with a count it may not exceed, and refuse a listed target
that has come down to four. The list only shrinks.

Every entry is one cause: two vd disk specs (vdb and vdc) plus the vda
filler, the rootfs and the coverage disk make five. The xfstests shards are
all made by xfstests_test (test/qemu/xfstests.bzl); nfs_test has the same two
specs. Row F550 of docs/plan/followups.tsv moves those disks behind one
virtio-scsi controller, and each target leaves this list in that change.
"""

KNOWN_OVER_LIMIT = {
    "//test/qemu:nfs_test": 5,
}
