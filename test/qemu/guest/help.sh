#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# dcfs --help and --version, run under the installed name `dcfs`, and
# mount.dcfs -V.
FAILED=0
. "$(dirname "$0")/lib.sh"

DCFS=/bin/dcfs

# Abseil exits 1 after --help whatever happens, so the status is not checked.
# dcfs has no flags of its own (the options are the wrapper's and Abseil's
# logging flags, README "Usage"), so --help says how dcfs is started.
out=$("$DCFS" --help 2>&1)
if echo "$out" | grep -q 'started by mount(8) as mount.dcfs'; then
	pass help-shows-usage
else
	fail help-shows-usage "output: $out"
fi

vout=$("$DCFS" --version 2>&1)
rc=$?
if [ "$rc" -eq 0 ]; then
	pass version-exit-status
else
	fail version-exit-status "exit status $rc, want 0"
fi
if echo "$vout" | grep -q '^dcfs [0-9A-Za-z]'; then
	pass version-line
else
	fail version-line "output: $vout"
fi

# mount.dcfs -V (the mount-helper convention) prints the version too.
vout=$(/sbin/mount.dcfs -V 2>&1)
rc=$?
if [ "$rc" -eq 0 ] && echo "$vout" | grep -q '^mount.dcfs (dcfs [0-9A-Za-z]'; then
	pass mount-helper-version
else
	fail mount-helper-version "rc=$rc output: $vout"
fi

# The plain command line is gone (decision 8): dcfs run under its own name
# says to use mount.dcfs and mounts nothing.
out=$("$DCFS" /src /mnt 2>&1)
rc=$?
if [ "$rc" -ne 0 ] && echo "$out" | grep -q 'mount.dcfs'; then
	pass plain-dcfs-points-to-wrapper
else
	fail plain-dcfs-points-to-wrapper "rc=$rc output: $out"
fi

exit "$FAILED"
