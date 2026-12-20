// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
/*
 * The two libhandle calls src/t_immutable.c makes, for the XFS_SUPER_MAGIC
 * branch that no FUSE file system takes (shim/xfs/handle.h). Both fail with
 * ENOSYS, which the test would report if the branch were ever reached.
 */
#include <errno.h>
#include <stddef.h>
#include <xfs/handle.h>

jdm_fshandle_t *jdm_getfshandle(char *mntpnt) {
  (void)mntpnt;
  errno = ENOSYS;
  return NULL;
}

int jdm_open(jdm_fshandle_t *fshp, struct xfs_bstat *statp, int oflags) {
  (void)fshp;
  (void)statp;
  (void)oflags;
  errno = ENOSYS;
  return -1;
}
