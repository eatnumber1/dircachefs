// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_NFS_CLIENT_H_
#define DCFS_NFS_CLIENT_H_
// What dcfs needs of the kernel's NFS client under an NFS SOURCE, checked when
// a run starts.

#include <string>
#include <string_view>

#include "absl/base/thread_annotations.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "dcfs/disk_wait.h"

namespace dcfs {

// Whether the client takes delegations of directories: Y or N and a newline.
// Linux v6.12 and v6.18 have no such parameter, and their clients take none.
inline constexpr std::string_view kDirectoryDelegationsFile =
    "/sys/module/nfsv4/parameters/directory_delegations";

// Where the kernel has the parameters of its modules, on any that has modules:
// without it, that the file above is missing says nothing.
inline constexpr std::string_view kModulesDirectory = "/sys/module";

// Whether the client sends and takes the ids of users as numbers under
// sec=sys, and not as names that a daemon maps: Y or N and a newline.
inline constexpr std::string_view kNumericIdsFile =
    "/sys/module/nfs/parameters/nfs4_disable_idmapping";

// Refuses a mount by its options, SOURCE's SuperblockOptions (mounts_below.h),
// if they make it answer otherwise than a native file system (manual, "Network
// backings"; row F3181): NFS below 4.1; a request that fails while the server
// or the network is away, as the server may still do it after dcfs has looked;
// a server that knows users by anything but their numbers. A remount cannot
// change them while dcfs runs. Not seen: another mount of that server, made
// first in the same network namespace, sets fatal_neterrors for this one too,
// which goes on showing its own (fs/nfs/client.c:nfs_match_client).
// Pinned: NfsFactsTest.AMountShowsWhatDcfsAsksOfItsOptions
// Pinned: NfsFactsTest.ARemountChangesNoneOfTheOptionsThatDcfsAsksFor
absl::Status RefuseMountOptions(std::string_view options);

// Refuses a client that maps ids by names. `read` is what
// ReadProcFile(kNumericIdsFile) gave. A name that the server or the daemon does
// not know becomes another user, or fails the call. A mount keeps what the file
// said when it was made, and shares that with the export's other mounts: see
// RefuseMountWithIdsByName. The file counts still: Linux v6.12's client reads
// it again whenever it asks anew what the server can do
// (fs/nfs/nfs4proc.c:nfs4_server_capabilities).
// Read, not pinned: a chown could give a file to nobody
absl::Status RefuseIdsByName(const absl::StatusOr<std::string> &read);

// The same of SOURCE's mount itself, by what ReadMountStats gave: one that was
// made while the file said N, or whose server has refused a number since, which
// has the client send names from then on
// (fs/nfs/nfs4proc.c:nfs4_handle_exception, NFS4ERR_BADOWNER). A server that
// refuses them but has not been asked yet is not seen.
// Pinned: NfsFactsTest.AMountShowsWhetherItSendsIdsAsNumbers
absl::Status RefuseMountWithIdsByName(
    const absl::StatusOr<std::string> &mountstats);

// Asks the server to remove an xattr that no file has from `directory`, as
// root: it changes nothing, and says ENODATA only once it has found that root
// may write there. It asks with a group that root does not have, as the client
// itself answers EACCES for credentials that it knows may not write, whatever
// the reason (an export or a directory that is read-only).
// Pinned: NfsFactsTest.ARemovalOfAnXattrTellsASquashedRoot
absl::Status RemoveNobodysXattr(const FileDescriptor &directory)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

// Refuses a server that takes this machine's root for somebody else
// (root_squash, the default of exports(5), or all_squash). `removal` is what
// RemoveNobodysXattr(SOURCE's root) gave. It tells no squash where the user
// that root is taken for may write to that directory, nor on a read-only export
// or mount, nor where the server has no user xattrs (NFSv4.1, some file
// systems): then the log does at the first refusal (NoteIfRootIsRefused).
// Pinned: NfsFactsTest.ARemovalOfAnXattrTellsASquashedRoot
absl::Status RefuseSquashedRoot(const absl::Status &removal);

// Refuses a client that takes delegations of directories. `read` is what
// ReadProcFile(kDirectoryDelegationsFile) gave, and `modules` whether
// kModulesDirectory is there.
//
// Such a client may take the delegation with the reply that tells it of a
// change of the directory. It then goes on giving the names from before the
// change (fs/nfs/inode.c:nfs_update_inode, Linux v7.3.9), and dcfs would record
// another file under a name, or one that is gone.
// Pinned: NfsDelegationFactsTest.NamesUnderADelegationOfTheDirectory
absl::Status RefuseDirectoryDelegations(const absl::StatusOr<std::string> &read,
                                        const absl::Status &modules);

}  // namespace dcfs

#endif  // DCFS_NFS_CLIENT_H_
