#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# F1131: pynfs's locking groups against dcfs exported over NFSv4, and
# against the same backing exported plain -- the differential that
# third_party/pynfs/README.md specifies. Thin glue: the C++ runner
# (/opt/pynfs/runner, laid into //third_party/debian:rootfs_pynfs) does all
# of it -- mounts the backing, starts dcfs and knfsd, generates the suite's
# XDR modules, exports each filesystem in turn, drives pynfs's own
# testserver.py twice, and compares every test code's outcome. Its arguments
# are pynfs codes and flags for both runs; none means the checked-in list
# /opt/pynfs/locking_tests.txt (third_party/pynfs/locking_tests.txt).
FAILED=0
. "$(dirname "$0")/lib.sh"
# The commands the runner execs in this chroot (its own audit; lib.sh's
# GUEST_COMMANDS is the busybox initramfs's set, not this Debian one --
# guest/nfs.sh names its own for the same reason). mount and umount are
# /usr/bin's; the runner execs each by absolute path.
# testutil is in /usr/local/bin (install_dcfs_into), which the chroot PATH
# lacks: it is named by its path, or every run reports it missing (the exec
# below drops FAILED, so the run goes on).
require_commands python3 rpcbind rpc.idmapd rpc.nfsd rpc.mountd exportfs \
	mount umount /usr/local/bin/testutil
exec /opt/pynfs/runner "$@"
