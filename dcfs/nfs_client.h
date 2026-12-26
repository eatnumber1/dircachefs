// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_NFS_CLIENT_H_
#define DCFS_NFS_CLIENT_H_
// What dcfs needs of the kernel's NFS client under an NFS SOURCE, checked when
// a run starts.

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// Whether the client takes delegations of directories: Y or N and a newline.
// Linux v6.12 and v6.18 have no such parameter, and their clients take none.
inline constexpr std::string_view kDirectoryDelegationsFile =
    "/sys/module/nfsv4/parameters/directory_delegations";

// Where the kernel has the parameters of its modules, on any that has modules:
// without it, that the file above is missing says nothing.
inline constexpr std::string_view kModulesDirectory = "/sys/module";

// Whether a mount with these options (SuperblockOptions, mounts_below.h) may
// speak NFSv4, the first version with delegations: unless they say vers=3.
bool SpeaksNfs4(std::string_view options);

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
