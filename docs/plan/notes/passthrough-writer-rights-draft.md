# A FUSE passthrough write judged by the writer's rights

Row 14 of `kernel-patches.md`, and row 10 with it. The design of the patch,
with its first sketch, from reading Linux v7.3-rc7. The patch itself is made
for v7.4, built and tested ("What was tested"); it is not sent. russ sends it.

## The problem

The kernel makes a passthrough write with the credentials of the thread that
registered the backing file (fs/fuse/backing.c:`fuse_backing_open`,
fs/backing-file.c:`backing_file_write_iter`). The registration asks for
`CAP_SYS_ADMIN`, so that thread is in practice root, with every capability.
What the backing filesystem asks of the writer, it then asks of the daemon:

- `CAP_SYS_RESOURCE`: ext4's quota limits (fs/quota/dquot.c:
  `ignore_hardlimit`), its blocks reserved for root (fs/ext4/balloc.c:
  `ext4_has_free_clusters`), btrfs's qgroup limits under `quota_override`
  (fs/btrfs/qgroup.c:`qgroup_reserve`). ext4's reserve also asks the fsuid
  and the groups.
- `CAP_FSETID` and the groups: whether the write clears the setuid and
  setgid bits (fs/attr.c:`setattr_should_drop_suidgid`). This is row 10, and
  minor: a daemon can clear them itself, as dcfs does.

So any user goes past their own hard limit and into the reserve. Measured on
6.12.122, 6.18.68 and 7.3.9 by `WhoMayExceedAQuotaThroughPassthrough` and
`WhoMayUseTheReserveThroughPassthrough`
(`test/qemu/guest/kernel_facts_passthrough_rights_test.cc`).

A daemon cannot mend it. Registering without the capability refuses root
what root may do, the same tests show; an inode takes one backing file, so
one registration serves every opener; and an open file can be handed to a
process with other rights, so the opener's rights are not the writer's.

overlayfs, the other user of these helpers, takes `CAP_SYS_RESOURCE` out of
its mounter's credentials: "Never override disk quota limits or use reserved
space" (fs/overlayfs/super.c). That is wrong for root the other way round.

## The change

A flag of both registration calls. Without it nothing changes, and a kernel
that does not know it answers `EINVAL`, so a daemon learns by asking.

- `FUSE_DEV_IOC_BACKING_OPEN`: in `fuse_backing_map.flags`, where today
  anything but 0 is `EINVAL`.
- `FUSE_DEV_IOC_BACKING_CREATE`, new in Linux v7.4
  (fs/fuse/backing.c:`fuse_backing_open_64`): in
  `struct fuse_backing_create_in`, whose `padding`, which has to be 0, becomes
  `flags`. The daemon chooses the id there. A daemon that negotiates
  `FUSE_PASSTHROUGH_V2` in `INIT` can use only this call, one that does not
  only the older.

With it, a write or a splice to the file runs with a copy of the
registration's credentials that has the writer's ids, groups, capabilities
and user namespace. The security module's label stays the registration's.

- The user namespace has to come with the capabilities. They count only
  within it; a container root's set, read against the daemon's namespace,
  would be real root's.
- Reads and `mmap` stay as they are: no check there asks for these rights,
  and a store through a mapping already runs as the task that faults
  (`AStoreThroughAMappingUsesTheFaultersRights`).
- The copy is kept in the `fuse_file` with a reference to the credentials it
  was made for, under the inode lock that both write paths hold. Credentials
  do not change once in use, so the same pointer means the same rights. One
  writer costs one copy for each open file; writers that alternate on one
  open file cost a copy at each turn.

The sketch is of v7.3-rc7, which has the older call only; the patch for v7.4
puts the flag through `fuse_backing_new`, which both calls share.

```diff
--- a/include/uapi/linux/fuse.h
+++ b/include/uapi/linux/fuse.h
+/* Judge writes by the writer's ids, groups and capabilities */
+#define FUSE_BACKING_WRITER_RIGHTS	(1 << 0)
+
 struct fuse_backing_map {
--- a/fs/fuse/backing.c
+++ b/fs/fuse/backing.c
@@ fuse_backing_open
-	if (map->flags || map->padding)
+	if (map->flags & ~FUSE_BACKING_WRITER_RIGHTS || map->padding)
 		goto out;
@@
 	fb->cred = get_current_cred();
+	fb->writer_rights = map->flags & FUSE_BACKING_WRITER_RIGHTS;
--- a/fs/fuse/passthrough.c
+++ b/fs/fuse/passthrough.c
+/* The credentials of a write; under the inode lock. */
+static const struct cred *fuse_passthrough_write_cred(struct fuse_file *ff)
+{
+	const struct cred *writer = current_cred();
+	struct cred *cred;
+
+	if (!ff->writer_rights)
+		return ff->cred;
+	if (ff->writer == writer)
+		return ff->write_cred;
+
+	/* The registration's, its security label with them. */
+	scoped_with_creds(ff->cred)
+		cred = prepare_creds();
+	if (!cred)
+		return NULL;
+
+	cred->euid = writer->euid;
+	cred->egid = writer->egid;
+	cred->fsuid = writer->fsuid;
+	cred->fsgid = writer->fsgid;
+	set_groups(cred, writer->group_info);
+	cred->cap_permitted = writer->cap_permitted;
+	cred->cap_effective = writer->cap_effective;
+	put_user_ns(cred->user_ns);
+	cred->user_ns = get_user_ns(writer->user_ns);
+
+	put_cred(ff->write_cred);
+	put_cred(ff->writer);
+	ff->write_cred = cred;
+	ff->writer = get_cred(writer);
+	return cred;
+}
@@ fuse_passthrough_write_iter, and fuse_passthrough_splice_write alike
 	struct backing_file_ctx ctx = {
-		.cred = ff->cred,
 		.end_write = fuse_passthrough_end_write,
 	};
@@
 	inode_lock(inode);
+	ctx.cred = fuse_passthrough_write_cred(ff);
+	if (!ctx.cred) {
+		inode_unlock(inode);
+		return -ENOMEM;
+	}
```

`fuse_passthrough_open` copies `writer_rights` from the `fuse_backing`, and
`fuse_passthrough_release` drops the two references.

## What the backing file then checks, and what could be refused

| Check | Today | With the flag | Refused that works today |
|---|---|---|---|
| quota, reserve, qgroup limits | the daemon | the writer | yes: the point of the patch, as natively |
| setuid and setgid removal by the backing file | the daemon, so a setgid bit can survive | the writer | no write is refused; the bits go as natively (row 10) |
| the FUSE file's own removal (`file_remove_privs` in `backing_file_write_iter`) | the writer | the writer | no |
| the security module (`rw_verify_area`, `security_file_permission`) | the daemon's label | the daemon's label | no |
| NFS as the backing | the credentials the backing file was opened with (fs/nfs/inode.c:`alloc_nfs_open_context`) | the same | no |

A `grep` for `capable`, `current_fsuid` and `current_cred` in fs/iomap, in
ext4's `file.c` and `inode.c`, in `xfs_file.c` and in btrfs's `file.c` and
`direct-io.c` finds nothing else on the write path. Other filesystems (CIFS,
Ceph, 9p, another FUSE) were not read.

One allowance is left: a security module can deny a process a capability
that its credentials hold. That question is asked with the label, so the
daemon's answers, and such a root would still go past the limits.

## The simpler form, and why not

Passing `current_cred()` whole is a few lines and no copy. The security
module then judges the writer on the backing file, which is not the file the
writer opened:

- SELinux checks the writer's label against the backing file's
  (`selinux_revalidate_file_permission`), where the policy may allow only the
  FUSE mount's.
- AppArmor looks up the backing file's path as the writer sees it. dcfs
  serves from a private clone that is attached nowhere, so a confined writer
  gets a disconnected path (security/apparmor/path.c:`disconnect`), which a
  profile refuses unless it says `attach_disconnected`.

Both would refuse writes that work today. The daemon's credentials were
proposed on purpose, in ["fuse: Use daemon creds in passthrough
mode"](https://patchwork.kernel.org/project/linux-fsdevel/patch/20210118192748.584213-8-balsini@android.com/mbox)
(2021), so expect the question.

## What was tested

On 2026-12-26, in QEMU guests on x86-64 with ext4, by a local version of
`kernel_facts_passthrough_rights_test`:

- v7.4 with the patch: with the flag, by either call, every write ends as
  natively. The cases are the quota and the reserve for a user, root, and root
  without `CAP_SYS_RESOURCE`; the quota for root of a user namespace, and for
  an open file that root and a user write in turn, `sendfile` too; and the
  mode left of a file with set-id bits. Without the flag nothing changed.
- v7.4 without it: the flag is `EINVAL`, and the same cases differ.
- With lockdep and KASAN the kernel reported nothing, and with lockdep alone
  no credentials were left after 400 opens.

Not tested: a security module, btrfs, DAX and extent map backing, other
architectures, and the cost of writers that alternate.

## Before it is sent

1. russ reads it, corrects the mail's account of how AI was used, and signs
   it off.
2. The mail asks the reviewers whether `ucounts` should follow the user
   namespace in the copy (nothing on the write path was found to use it),
   whether they prefer a helper in `kernel/cred.c`, and whether the flag should
   cover the inode operations of a later series.
3. A writer's credentials stay referenced until the file is closed or
   another writer comes, their keyrings with them. The mail says so.
4. Search the linux-fsdevel and fuse-devel archives again. One web search on
   2026-12-26 found no such proposal for the writer's rights. The struct is
   moving, though: Joanne Koong's series "fuse: extend passthrough to inode
   operations" (v2, 2026-05-16, still discussed on 2026-09-15) changes
   `struct fuse_backing_map`, and Amir Goldstein proposed a new registration
   call there. Read that thread first: the flag may have to go where the
   series puts its own.

## What dcfs does once a kernel has it

It registers with the flag, and without it where the answer is `EINVAL`. The
README's limitation then holds only for older kernels.
