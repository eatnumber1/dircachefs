# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The one place the options of the xfs the guests test on are written.

xfsprogs 7.0 made exchange-range and parent pointers default; trixie's 6.13
does not, and dcfs's xfs tests need them (fs/xfs/libxfs/xfs_format.h:
XFS_SB_FEAT_INCOMPAT_EXCHRANGE, XFS_SB_FEAT_INCOMPAT_PARENT). The value is a
comma-joined word list, which the runners (run-qemu.sh, uml_runner) read as
the word `dcfs_xfs_mkfs=` of the kernel command line and format the disks of
the host with, and which the guest's scripts and tests (guest/ramdisk_lib.sh,
guest/dcfs_xfstests_plan.h, guest/sync_point_cost_test.cc) read from the same word.
//test/qemu:xfs_features_test checks that an xfs a guest test gets has them.
"""

XFS_MKFS_OPTIONS = "-i,exchange=1,-n,parent=1"

# The kernel command-line word every guest gets.
XFS_MKFS_WORD = "dcfs_xfs_mkfs=" + XFS_MKFS_OPTIONS
