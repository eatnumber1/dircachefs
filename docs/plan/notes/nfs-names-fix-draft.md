# The NFS client keeps the old names of a directory under a delegation

Found by `kernel_facts_nfs_test` on 2026-12-25; row 13 of
`kernel-patches.md`. russ sent the reproducer to the author on the same day
(F2024). The kernel with the patch is bedrock's
`//third_party/linux:qemu_latest_nfs_names_fix`, and
`//test/qemu:nfs_directory_names_fix_test` boots it.

## Upstream has a patch, not merged

George Vernon posted the patch below to linux-nfs on 2026-12-08, message-id
`<20261208174649.207365-1-george.vernon@canonical.com>`. When I read the
archive (yhbt.net/lore/linux-nfs) it had no reply. `_nfs4_proc_getattr` of
Linus's tree (Makefile 7.4.0, fetched 2026-12-25) and of v7.3.11 has no
`nfs_refresh_inode` there. Anna Schumaker's "Fix directory delegation
verifier checks" (`dir.c`) and Tom Haynes's "don't skip revalidate on
directory delegation when attrs flagged stale" (`__nfs_revalidate_inode`;
its check is in v7.3.9 as `NFS_INO_INVALID_ATTR`) are about other things.

```diff
Subject: [PATCH] NFSv4: Apply attributes before installing a directory delegation

Link: https://bugs.launchpad.net/ubuntu/resolute/+source/linux/+bug/2178273
Fixes: 156b09482933 ("NFS: Request a directory delegation on ACCESS, CREATE, and UNLINK")
Cc: stable@vger.kernel.org
Signed-off-by: George Vernon <george.vernon@canonical.com>
---
--- a/fs/nfs/nfs4proc.c
+++ b/fs/nfs/nfs4proc.c
@@ -4495,6 +4495,10 @@ static int _nfs4_proc_getattr(struct nfs_server *server, struct nfs_fh *fhandle,
 		case 0:
 			if (gdd_res.status != GDD4_OK)
 				break;
+			/* Attributes must be applied before the delegation is installed */
+			status = nfs_refresh_inode(inode, fattr);
+			if (status)
+				break;
 			nfs_inode_set_delegation(inode, current_cred(),
 						 FMODE_READ, &gdd_res.deleg, 0,
 						 NFS4_OPEN_DELEGATE_READ);
```

## Cause, read in the v7.3.9 tarball

`_nfs4_proc_getattr` (`fs/nfs/nfs4proc.c`) sends GET_DIR_DELEGATION with the
GETATTR and, if it is granted, calls `nfs_inode_set_delegation` on return.
Its caller `__nfs_revalidate_inode` (`fs/nfs/inode.c`) calls
`nfs_refresh_inode` only afterwards. `nfs_update_inode` then has
`have_delegation` true, and with a new change attribute it skips
`nfs_force_lookup_revalidate` (that is under the test for no
writers and no delegation): the dentries' verifiers still match, so the
names from before stay current.

Callers that record a delegation, and whether the reply's attributes are
taken in first:

- `_nfs4_proc_getattr`, directories only (`should_request_dir_deleg`): no.
  The flaw.
- `nfs4_process_delegation` from `_nfs4_opendata_to_nfs4_state`, files:
  yes, `nfs4_opendata_find_nfs4_state` takes them in first
  (`nfs4proc.c:2055-2061`).
- The same from `_nfs4_opendata_reclaim_to_nfs4_state`: yes,
  `nfs_refresh_inode` first (`nfs4proc.c:2024`).
- `nfs_inode_reclaim_delegation` with a delegation held only updates it.
- Every other `->getattr` caller passes `inode == NULL`, so no delegation is
  asked for.

Introduced by 156b09482933 (Anna Schumaker, 2025-11-04, first in v6.19-rc1):
`git log -S` on `nfs4proc.c` of Linus's tree shows that commit added both
the request and the `nfs_inode_set_delegation` call after the RPC.

## Measured

Bazel, QEMU guests, v7.3.9 built by us, the guest's knfsd as server. A is
v7.3.9; B is v7.3.9 with the patch above.

The reproducer, in the guest, on NFSv4.2: A says "wrong" (a: server 7535,
client 7528; gone: server none, client 7529; new: server 7537, client none),
B says "right".

The names after the server changed a directory, in
`NamesUnderADelegationOfTheDirectory` and `ALongListingLeavesTheOldNames`,
NFSv4.1 and 4.2 alike:

- statx, statx_twice, own_create: A has "a old, gone there, new none"; B
  has the server's names.
- listed: A has "a new, gone there, new there"; B has the server's names.
- another_change, delegated_before, without_delegations, no_lookup_cache:
  the server's names on both.
- 600-name listing, default options: A has 273 old names; B has none.
- 600-name listing, lookupcache=none or rdirplus=force: none old on both.

`kernel_facts_nfs_test_latest` on A: 52 passed. On B, the same test: 50
passed, and only those two cases, which pin the old names, failed. The
other NFS tests of 7.3 passed on B: `nfs_acl_test`, `nfs_removal_test`,
`nfs_recall_test`, `nfs_listing_test`. `nfs_recall_test` failed once, in a
run whose text was not kept, in the first run on B's kernel. In 300 runs on
each it failed once on A and never on B: the test took a returned delegation
to have left nfsd's list when the server's open went on, and nfsd ends the
lease first. The test waits for the list now.

What a delegation is for is kept: with the delegation held and nothing
changed, `ADelegatedDirectoryAsksNothingAgain` (in `kernel_facts_nfs_test.cc`)
sends no request for five rounds of a forced statx, a
listing and lookups, on A and on B. After a change, B's long listing costs
546 LOOKUPs where A's made none, because its names are now the server's.

## Reproducer

Plain shell, one machine: knfsd and a loopback NFSv4.2 mount. No wait.
`stat --cached=never` is statx with `AT_STATX_FORCE_SYNC`.

```sh
#!/bin/sh
# Does the Linux NFS client keep the old names of a directory after the server
# changed it? Run as root with an NFS server running and a client of Linux 6.19
# or later (directory delegations). Prints "right" (exit 0) if the client has
# the server's names, "wrong" (exit 1) if it has the old ones; exit 2: no setup.
set -eu

parent=${TMPDIR:-/var/tmp}
server=$(mktemp -d "$parent/names-server.XXXXXX")
client=$(mktemp -d "$parent/names-client.XXXXXX")
chmod 755 "$server"

cleanup() {
	umount "$client" 2>/dev/null || true
	exportfs -u "127.0.0.1:$server" 2>/dev/null || true
	rmdir "$client" 2>/dev/null || true
	rm -rf "$server"
}
trap cleanup EXIT

die() {
	echo "$*" >&2
	exit 2
}

# The inode number of $1, or "none".
inode() {
	stat -c %i "$1" 2>/dev/null || echo none
}

mkdir "$server/d"
touch "$server/d/a" "$server/d/gone"
exportfs -o rw,sync,no_subtree_check,no_root_squash,fsid=4242 \
	"127.0.0.1:$server" || die "exportfs failed"
mount -t nfs4 -o vers=4.2 "127.0.0.1:$server" "$client" || die "mount failed"
dir="$client/d"

# The client lists the directory (its names, and its permission, which makes
# it ask for a directory delegation with its next GETATTR) and looks up "a",
# "gone" and "new", of which "new" is not there.
ls "$dir" >/dev/null
inode "$dir/a" >/dev/null
inode "$dir/gone" >/dev/null
inode "$dir/new" >/dev/null

# The server gives "a" to another file, removes "gone" and makes "new".
mv "$server/d/a" "$server/d/first"
touch "$server/d/a" "$server/d/new"
rm "$server/d/gone"

# The client asks the server about the directory (stat --cached=never is
# statx with AT_STATX_FORCE_SYNC, so it does not depend on a timeout). The
# GETATTR is the one that can bring the delegation.
stat --cached=never "$dir" >/dev/null || die "stat --cached=never failed"

echo "kernel $(uname -r), directory_delegations=$(
	cat /sys/module/nfsv4/parameters/directory_delegations 2>/dev/null ||
		echo absent)"
status=0
for name in a gone new; do
	there=$(inode "$server/d/$name")
	here=$(inode "$dir/$name")
	if [ "$here" = "$there" ]; then
		echo "$name: server $there, client $here"
	else
		echo "$name: server $there, client $here  <- not the server's"
		status=1
	fi
done
if [ "$status" = 0 ]; then
	echo right
else
	echo wrong
fi
exit "$status"
```

## Not checked

The error path (`nfs_refresh_inode` fails, and the delegation the server
granted is neither recorded nor returned). Kernels other than 7.3.9
(mainline and v7.3.11 only by reading), NFSv4.0, a server other than knfsd,
and a delegation of a file.

## What dcfs does

`kernel_facts_nfs_test` pins the old names on v7.3.9 as they are, and
on B the server's (`AttributesAreTakenBeforeTheDelegation`). When a release has
the patch, `kernel_facts_nfs_test_latest` turns red, which is the sign to change
the pins and the NFS refusal of F3181, and to take B out.
