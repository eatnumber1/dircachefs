# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The file systems dcfs is tested on, in one place (row F3064).

Every macro and every family of test/qemu/BUILD.bazel takes its file systems
from here. SUPPORTED_FILESYSTEMS is what README.md's "Supported file systems"
line names and what the nightly matrix runs: every test of a family that is
general runs on each of them every night. //tools:supported_filesystems_test
holds the three to each other. A file system joins the list when dcfs may
start on it, not before its harness exists.
"""

SUPPORTED_FILESYSTEMS = ["ext4", "xfs", "btrfs"]

# The file system a landing runs a general family on (row F3064): ext4, made
# without a journal. "General" here means no more than this: ext4 without a
# journal takes dcfs's generic sync scheme, and in all else dcfs treats it as
# ext4. It does not stand for an unknown file system.
LANDING_FILESYSTEM = "ext4"

# File systems that some test target is for and that are not supported (yet):
# their targets are named <name>_<file system> like the others, and a target
# for a file system in neither list is refused by the test.
UNSUPPORTED_FILESYSTEMS = []
