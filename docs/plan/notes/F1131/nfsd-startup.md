# F1131: failed nfsd startup can leave threads running

The guest pins `nfs-kernel-server` 1:2.6.2-4+deb12u1 in
`third_party/debian/packages.lock`. Read its matching Debian nfs-utils
source, 2.6.2-4+deb12u1: the upstream archive and Debian patch archive have
the SHA-256 values in that version's `.dsc`, and none of the Debian patches
changes the following nfsd functions.

- `utils/nfsd/nfssvc.c:nfssvc_threads` writes the requested count to
  `/proc/fs/nfsd/threads`, closes the file, and returns -1 if the write did
  not return the full buffer length. It does not write zero on failure.
- `utils/nfsd/nfsd.c:main` returns nonzero when `nfssvc_threads` fails,
  without undoing that write.

The reason failure need not mean that no thread started is in the guest's
Linux v6.18.65 source:

1. `fs/nfsd/nfsctl.c:nfsctl_transaction_write` dispatches the threads-file
   write to `:write_threads`; a negative result is returned to userspace.
2. `fs/nfsd/nfsctl.c:write_threads` calls `fs/nfsd/nfssvc.c:nfsd_svc`, which
   calls `:nfsd_set_nrthreads`. Its single-count path calls
   `net/sunrpc/svc.c:svc_set_num_threads`.
3. `net/sunrpc/svc.c:svc_start_kthreads` starts threads one at a time. If
   allocating or starting a later thread fails, it returns the error without
   stopping the threads started in earlier iterations.
4. `fs/nfsd/nfssvc.c:nfsd_svc` destroys the service on its error path only
   when the thread count is zero. The partial-start case therefore survives
   the failed write and nfs-utils' failure exit.

`pynfs_runner.cc:StartKnfsd` arms its thread cleanup before invoking nfsd for
this reason. The `rpc.nfsd` acquisition-failure cell in
`pynfs_runner_cleanup_test.cc:AcquisitionFailure.ReleasesEveryEarlierAcquisition`
models a nonzero thread count with a failed startup command and requires
the later zero-count command to release it.

Sources read:

- <https://deb.debian.org/debian/pool/main/n/nfs-utils/nfs-utils_2.6.2-4+deb12u1.dsc>
- <https://deb.debian.org/debian/pool/main/n/nfs-utils/nfs-utils_2.6.2.orig.tar.xz>
- <https://deb.debian.org/debian/pool/main/n/nfs-utils/nfs-utils_2.6.2-4+deb12u1.debian.tar.xz>
- Linux stable tag v6.18.65, `fs/nfsd/nfsctl.c`, `fs/nfsd/nfssvc.c` and
  `net/sunrpc/svc.c`, read from <https://github.com/gregkh/linux/tree/v6.18.65>.
