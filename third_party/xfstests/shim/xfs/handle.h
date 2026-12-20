// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
/*
 * A stand-in for xfsprogs' <xfs/handle.h> (libhandle), written for this
 * repository. src/t_immutable.c opens a file by its XFS handle only when the
 * file system under test reports XFS_SUPER_MAGIC; through dcfs it reports
 * FUSE's, so that branch is compiled and never taken. Declaring the calls and
 * answering them with ENOSYS (jdm_stub.c) is enough to link the program.
 */
#ifndef DCFS_XFSTESTS_SHIM_XFS_HANDLE_H
#define DCFS_XFSTESTS_SHIM_XFS_HANDLE_H

#include <stdint.h>
#include <xfs/xfs.h>

typedef uint64_t xfs_ino_t;
typedef struct jdm_fshandle jdm_fshandle_t;

jdm_fshandle_t *jdm_getfshandle(char *mntpnt);
int jdm_open(jdm_fshandle_t *fshp, struct xfs_bstat *statp, int oflags);

#endif
