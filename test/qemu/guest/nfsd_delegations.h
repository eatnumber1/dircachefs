// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What nfsd says it has delegated, read from its own list
// (/proc/fs/nfsd/clients/*/states): shared by the guest tests that judge a
// client's delegations by the server's state and not by the client's.
#ifndef DCFS_TEST_QEMU_GUEST_NFSD_DELEGATIONS_H_
#define DCFS_TEST_QEMU_GUEST_NFSD_DELEGATIONS_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// A delegation nfsd lists (fs/nfsd/nfs4state.c:nfs4_show_deleg): the export's
// inode number, its access, and the file name the line carries, which is only
// the last two components, and "/" for a file opened by a handle with no
// connected dentry. A file is named by its inode number; 0 is a delegation
// the server lists with no file, which it is taking down.
struct Delegation {
  uint64_t inode = 0;
  std::string access;
  std::string name;
};

// Every delegation of every client in `clients_dir` (the directory
// /proc/fs/nfsd/clients as this process sees it), in the order nfsd lists
// them.
absl::StatusOr<std::vector<Delegation>> ListDelegations(
    std::string_view clients_dir);

// The delegations of ListDelegations without that of the root directory of the
// export `export_dir` (as this process sees it): from Linux 7.3 the client
// asks for a delegation of the directory it mounts and keeps it while it is
// mounted (fs/nfs/nfs4proc.c:nfs_request_directory_delegation, v7.3.9), where
// no kernel before has any, so the list of a mount that holds nothing else
// has it too. It is returned at the unmount, not by a forget.
absl::StatusOr<std::vector<Delegation>> ListDelegationsButRoot(
    std::string_view clients_dir, std::string_view export_dir);

// The regular files of the NFS mount `mount` that this process holds open
// (its descriptors, /proc/self/fd), by the server's inode number: the files
// dcfs holds until their FORGET (HoldUntilForget).
absl::StatusOr<absl::btree_set<uint64_t>> RegularFilesHeld(
    std::string_view mount);

// Whether nfsd gives a write delegation for an open that only writes: from
// Linux 6.17 (fs/nfsd/nfs4state.c:nfs4_set_delegation, commit e7a8ebc305f2).
// Before, it gives one only for an open that reads as well.
absl::StatusOr<bool> NfsdDelegatesAWriteOnlyOpen();

// Has the kernel note each recall of a delegation from now on, which nfsd makes
// when something else uses the file or directory in a way that conflicts
// (fs/nfsd/nfs4state.c:nfsd_break_deleg_cb). To be called when nfsd runs.
absl::Status NoteRecalls();

// An error, with the recalls, if one was noted. A test that needs the server to
// give a delegation asks this once it has it. nfsd gives none for a handle that
// is, or by chance looks like, one whose delegation it recalled in the last 30
// to 60 s: it keeps three bits of a hash of each in a table of 256
// (fs/nfsd/nfs4state.c:delegation_blocked, block_delegations; Linux v6.12.122,
// v6.18.68 and v7.3.9), and a handle has the random generation of its inode.
// The table is the module's and outlives a restart of nfsd.
absl::Status NoRecallYet();

}  // namespace dcfs

#endif  // DCFS_TEST_QEMU_GUEST_NFSD_DELEGATIONS_H_
