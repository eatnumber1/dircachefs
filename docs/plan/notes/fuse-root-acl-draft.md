# The ACLs of a FUSE mount's root are never cached

Row 16 of `kernel-patches.md`; what it costs dcfs is row F3213. The patch is
written and tried, and not sent. russ sends it.

## The mail's text, a draft

fuse: let the root's ACLs be cached with FUSE_POSIX_ACL

fuse_init_inode() marks an inode ACL_DONT_CACHE unless the daemon has
negotiated FUSE_POSIX_ACL. The root inode is made in fill_super, before the
reply to FUSE_INIT, so it always gets the mark, and since
__forget_cached_acl() keeps ACL_DONT_CACHE the mark never goes. Every
permission check of the root that needs its ACL, that is by anybody but its
owner while the mode has group bits, then leaves the RCU walk and sends a
FUSE_GETXATTR.

Once INIT turns FUSE_POSIX_ACL on, make the root's ACLs ACL_NOT_CACHED.

## The patch

Against Linux v7.3.9; it applies to v6.18.68 with offsets.

```diff
diff --git a/fs/fuse/inode.c b/fs/fuse/inode.c
index e9552be..da26fda 100644
--- a/fs/fuse/inode.c
+++ b/fs/fuse/inode.c
@@ -1269,6 +1269,30 @@ struct fuse_init_args {
 	struct fuse_mount *fm;
 };
 
+/*
+ * The root inode is made before the reply to INIT says whether the daemon
+ * supports POSIX ACLs, so fuse_init_inode() has marked it ACL_DONT_CACHE, which
+ * forget_cached_acl() keeps. Let its ACLs be cached as any other inode's.
+ */
+static void fuse_cache_root_acls(struct fuse_conn *fc)
+{
+	struct inode *root;
+
+	down_read(&fc->killsb);
+	root = fuse_ilookup(fc, FUSE_ROOT_ID, NULL);
+	if (root) {
+		/*
+		 * Pairs with the cmpxchg() in __get_acl(): who sees
+		 * ACL_NOT_CACHED sees fc->posix_acl too, and so doesn't cache
+		 * that there is no ACL without asking the daemon.
+		 */
+		smp_store_release(&root->i_acl, ACL_NOT_CACHED);
+		smp_store_release(&root->i_default_acl, ACL_NOT_CACHED);
+		iput(root);
+	}
+	up_read(&fc->killsb);
+}
+
 static void process_init_reply(struct fuse_args *args, int error)
 {
 	struct fuse_init_args *ia = container_of(args, typeof(*ia), args);
@@ -1337,6 +1361,7 @@ static void process_init_reply(struct fuse_args *args, int error)
 			if ((flags & FUSE_POSIX_ACL)) {
 				fc->default_permissions = 1;
 				fc->posix_acl = 1;
+				fuse_cache_root_acls(fc);
 			}
 			if (flags & FUSE_CACHE_SYMLINKS)
 				fc->cache_symlinks = 1;
```

## What was tried

The raw FUSE test `FuseAclTest.TheAclOfTheRootIsNeverKept`
(`test/qemu/guest/kernel_facts_fuse_handles_test.cc`) reads the root's ACL
twice and counts the GETXATTRs:

| Kernel | Without the patch | With it |
|---|---|---|
| 6.12.122 | 2 | not built |
| 6.18.68 | 2 | 1 |
| 7.3.9 | 2 | 1 |

In an emulated guest on 6.18.68, over ext4, 10,000 warm stat calls by a user
who does not own the root took 1.6 s without the patch and 0.05 s with it.
With KVM the patch itself was not timed. What there is was measured over NFS,
with the server in the same guest: the calls take 0.14 to 0.15 s by absolute
paths and 0.01 s by relative ones, which skip the root, so the gain to expect
is some 14 microseconds a walk.

## Before it is sent

- See whether the newest kernel still needs it.
- Run checkpatch, lockdep, a virtiofs mount and the kernel's FUSE tests; none
  was run.
- Time it with KVM, for the mail.
- The Signed-off-by is russ's to give.
